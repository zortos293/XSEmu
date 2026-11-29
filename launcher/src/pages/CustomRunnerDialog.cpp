#include "CustomRunnerDialog.h"

#include "app/Services.h"
#include "core/CustomRunner.h"
#include "widgets/Button.h"
#include "widgets/Dialog.h"
#include "widgets/Text.h"

#include <QJsonDocument>
#include <QLineEdit>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QVBoxLayout>

#include <functional>
#include <memory>

namespace {

constexpr qsizetype kGithubResponseLimit = 2 * 1024 * 1024;

class CustomRunnerDialog : public Dialog {
public:
    CustomRunnerDialog(QWidget* window, Services& services)
        : Dialog(window, 560)
        , m_services(services)
        , m_network(new QNetworkAccessManager(this))
        , m_url(new QLineEdit)
        , m_status(new Label({}, Label::Style::Small, Theme::Role::Text2))
        , m_action(new Button(QStringLiteral("Check repository"), Button::Variant::Primary, Button::Size::Small))
    {
        setObjectName(QStringLiteral("customRunnerDialog"));
        setTitle(QStringLiteral("Add custom runner"));
        auto* hint = new Label(QStringLiteral("Paste the URL of a public GitHub repository with the VIctory Rust workspace layout."),
                               Label::Style::Small, Theme::Role::Text2);
        hint->setWordWrap(true);
        body()->addWidget(hint);
        body()->addSpacing(12);
        m_url->setObjectName(QStringLiteral("customRunnerUrl"));
        m_url->setAccessibleName(QStringLiteral("GitHub repository URL"));
        m_url->setPlaceholderText(QStringLiteral("https://github.com/owner/repository"));
        m_url->setProperty("framed", true);
        m_url->setMaxLength(220);
        body()->addWidget(m_url);
        body()->addSpacing(12);
        m_status->setObjectName(QStringLiteral("customRunnerStatus"));
        m_status->setTextFormat(Qt::PlainText);
        m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
        m_status->setWordWrap(true);
        body()->addWidget(m_status);
        m_action->setObjectName(QStringLiteral("customRunnerAction"));
        m_action->setEnabled(false);
        auto* cancel = new Button(QStringLiteral("Cancel"), Button::Variant::Secondary, Button::Size::Small);
        connect(cancel, &Button::clicked, this, &Dialog::dismiss);
        addButton(cancel);
        addButton(m_action);
        connect(m_url, &QLineEdit::textChanged, this, [this] {
            m_source = {};
            m_action->setText(QStringLiteral("Check repository"));
            m_action->setEnabled(!m_url->text().trimmed().isEmpty());
            m_status->clear();
        });
        connect(m_url, &QLineEdit::returnPressed, this, [this] {
            if (!m_url->isReadOnly() && m_source.isEmpty())
                inspect();
        });
        connect(m_action, &Button::clicked, this, [this] {
            if (m_source.isEmpty()) {
                inspect();
                return;
            }
            QString error;
            if (m_services.runners.buildCustom(m_repo, m_source, &error))
                dismiss();
            else
                m_status->setText(error);
        });
    }

private:
    void failed(const QString& message)
    {
        m_url->setReadOnly(false);
        m_action->setEnabled(true);
        m_status->setText(message);
    }

    // onError, when given, replaces the failure text; it gets the HTTP status (0 for a network error)
    void request(const QString& suffix, std::function<void(const QJsonObject&)> done, std::function<void(int)> onError = {})
    {
        QNetworkRequest request(QUrl(QStringLiteral("https://api.github.com/repos/") + m_repo + suffix));
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy);
        request.setRawHeader("Accept", "application/vnd.github+json");
        request.setRawHeader("User-Agent", "XSEmuLauncher");
        request.setTransferTimeout(15000);
        QNetworkReply* reply = m_network->get(request);
        auto bytes = std::make_shared<QByteArray>();
        const auto receive = [bytes, reply] {
            if (bytes->size() <= kGithubResponseLimit)
                bytes->append(reply->read(kGithubResponseLimit + 1 - bytes->size()));
            if (bytes->size() > kGithubResponseLimit && reply->isRunning())
                reply->abort();
        };
        connect(reply, &QNetworkReply::readyRead, this, receive);
        connect(reply, &QNetworkReply::finished, this, [this, reply, bytes, done = std::move(done), receive, onError = std::move(onError)] {
            receive();
            reply->deleteLater();
            if (reply->error() != QNetworkReply::NoError || bytes->size() > kGithubResponseLimit) {
                const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                if (onError) {
                    onError(code);
                    return;
                }
                failed(code == 404 ? QStringLiteral("GitHub couldn’t find a public repository at this URL.")
                                   : QStringLiteral("Couldn’t inspect the repository on GitHub. Check your connection or try again later."));
                return;
            }
            const QJsonObject value = QJsonDocument::fromJson(*bytes).object();
            if (value.isEmpty())
                failed(QStringLiteral("GitHub didn’t return a source record we can use."));
            else
                done(value);
        });
    }

    void inspect()
    {
        m_repo = CustomRunner::githubRepo(m_url->text()).toLower();
        if (m_repo.isEmpty()) {
            failed(QStringLiteral("Use a repository URL such as https://github.com/owner/repository."));
            return;
        }
        m_url->setReadOnly(true);
        m_action->setEnabled(false);
        m_status->setText(QStringLiteral("Checking the default branch on GitHub…"));
        request(QStringLiteral("/commits/HEAD"), [this](const QJsonObject& value) {
            QJsonObject source{{QStringLiteral("commit"), value.value(QStringLiteral("sha"))},
                               {QStringLiteral("tree"), value.value(QStringLiteral("commit")).toObject().value(QStringLiteral("tree")).toObject().value(QStringLiteral("sha"))},
                               {QStringLiteral("needsTables"), false}};
            const auto pin = CustomRunner::victory(m_repo, source);
            if (!pin) {
                failed(QStringLiteral("GitHub didn’t return a commit and tree we can pin."));
                return;
            }
            request(QStringLiteral("/git/trees/%1?recursive=1").arg(pin->tree), [this, source, pin = *pin](const QJsonObject& tree) mutable {
                bool needsTables = false;
                if (tree.value(QStringLiteral("sha")).toString() != pin.tree || !CustomRunner::matchesVictory(tree, &needsTables)) {
                    failed(QStringLiteral("This commit doesn’t match the supported VIctory workspace. It needs a Cargo lockfile and the VIctory app and format crates."));
                    return;
                }
                source.insert(QStringLiteral("needsTables"), needsTables);
                // what this fork's own CLI can do decides whether it can pre-cache, and with which
                // command: read it at the pinned commit rather than guessing from the layout
                const auto ready = [this, pin](QJsonObject pinned) {
                    m_source = pinned;
                    m_url->setReadOnly(false);
                    m_action->setText(QStringLiteral("Build and install"));
                    m_action->setEnabled(pin.isPinned());
                    m_status->setText(QStringLiteral("VIctory layout found at commit %1.\n\n%2").arg(
                        pin.commit, pin.isPinned()
                            ? QStringLiteral("Build and install compiles victory.exe on this PC. The project and its dependencies can run code during the build. Continue only if you trust this source. The executable won’t launch automatically.")
                            : QStringLiteral("Building this runner requires 64-bit Windows.")));
                };
                request(QStringLiteral("/contents/apps/victory/src/main.rs?ref=%1").arg(pin.commit),
                        [ready, source](const QJsonObject& file) {
                            QJsonObject pinned = source;
                            const QString contract = CustomRunner::precacheContract(
                                QByteArray::fromBase64(file.value(QStringLiteral("content")).toString().toUtf8()));
                            if (!contract.isEmpty())
                                pinned.insert(QStringLiteral("precache"), contract);
                            ready(pinned);
                        },
                        [this, ready, source](int code) {
                            // no such file: the fork has no CLI to read, so no pre-cache. Any other
                            // failure is transient (offline, rate limit) and must not be frozen into
                            // the saved runner, which would drop its pre-cache for good.
                            if (code == 404)
                                ready(source);
                            else
                                failed(QStringLiteral("Couldn’t read this fork’s command line from GitHub. Check your connection, or try again when GitHub’s rate limit resets."));
                        });
            });
        });
    }

    Services& m_services;
    QNetworkAccessManager* m_network;
    QLineEdit* m_url;
    Label* m_status;
    Button* m_action;
    QString m_repo;
    QJsonObject m_source;
};

}

void openCustomRunnerDialog(QWidget* window, Services& services)
{
    (new CustomRunnerDialog(window, services))->open();
}
