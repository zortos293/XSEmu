#include "ShareSettingsDialog.h"

#include "ImportSettingsDialog.h"
#include "ProfileCard.h"
#include "settings/SettingsKit.h"

#include "app/Services.h"
#include "core/SettingsProfile.h"
#include "widgets/Button.h"
#include "widgets/Card.h"
#include "widgets/Dialog.h"
#include "widgets/InfoNote.h"
#include "widgets/Text.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTimer>
#include <QVBoxLayout>

namespace {

inline QString tr(const char* s)
{
    return QCoreApplication::translate("ShareSettingsDialog", s);
}

constexpr int kDiscordLimit = 2000;

QString madeOn(const SettingsProfile::Profile& p)
{
    QStringList parts;
    if (!p.gpuModel.isEmpty())
        parts << tr("Made on %1").arg(p.gpuModel);
    if (!p.launcherVersion.isEmpty())
        parts << tr("launcher %1").arg(p.launcherVersion);
    return parts.join(QStringLiteral(" \u00B7 "));
}

QString breakableCode(const QString& code)
{
    constexpr qsizetype group = 4;
    const QStringView text(code);
    QString out;
    for (qsizetype i = 0; i < text.size(); i += group) {
        if (i > 0)
            out += QChar(0x200B);
        out += text.sliced(i, qMin(group, text.size() - i));
    }
    return out;
}

void open(QWidget* window, Services& s, SettingsProfile::Profile profile, const QString& title)
{
    const HardwareInfo& hw = s.hardware.info();
    profile.launcherVersion = QStringLiteral(XSEMU_VERSION);
    if (s.hardware.ready()) {
        profile.gpuVendor = Runners::vendorName(hw.gpuVendorId);
        profile.gpuModel = hw.gpuName;
    }

    auto* d = new Dialog(window, 560);
    d->setObjectName(QStringLiteral("shareSettings"));
    d->setIcon(QStringLiteral("external"), int(Theme::Tone::Accent));
    d->setTitle(title);
    QVBoxLayout* b = d->body();
    b->setSpacing(0);
    auto* lead = new Label(tr("Anyone with XSEmu Launcher can paste the code or open the file. They see exactly what would change before anything is applied."),
                           Label::Style::Small, Theme::Role::Text2);
    lead->setWordWrap(true);
    b->addWidget(lead);
    b->addSpacing(16);

    auto* fields = new QGridLayout;
    fields->setHorizontalSpacing(12);
    fields->setVerticalSpacing(8);
    auto* name = new QLineEdit(profile.name);
    name->setProperty("framed", true);
    name->setMaxLength(SettingsProfile::kNameMax);
    auto* note = new QLineEdit(profile.note);
    note->setObjectName(QStringLiteral("shareNote"));
    note->setProperty("framed", true);
    note->setMaxLength(SettingsProfile::kNoteMax);
    note->setPlaceholderText(tr("What these settings are good for (optional)"));
    fields->addWidget(new Label(tr("Name"), Label::Style::Small, Theme::Role::Text2), 0, 0);
    fields->addWidget(name, 0, 1);
    fields->addWidget(new Label(tr("Note"), Label::Style::Small, Theme::Role::Text2), 1, 0);
    fields->addWidget(note, 1, 1);
    fields->setColumnMinimumWidth(0, 48);
    b->addLayout(fields);
    b->addSpacing(16);

    auto* card = new ProfileCard(tr("Included"));
    for (const SettingsProfile::KeySpec& spec : SettingsProfile::keys()) {
        const QVariant v = profile.values.value(spec.key);
        if (!v.isValid())
            continue;
        const bool pinned = spec.kind == SettingsProfile::KeySpec::Kind::Runner && !profile.runnerVersion.isEmpty();
        QString value = SettingsProfile::valueLabel(spec.key, v);
        if (pinned)
            value = tr("%1 · pinned %2").arg(value, profile.runnerVersion);
        else if (spec.kind == SettingsProfile::KeySpec::Kind::RunProfile)
            value += tr(" · paths on this PC stay here");
        card->addRow(spec.label, value);
    }
    const bool empty = profile.values.isEmpty();
    if (empty)
        card->addMessage(tr("Nothing to share yet: this game follows the launcher defaults. Choose overrides in its details first."));
    card->setTrailing(empty ? tr("None") : profile.values.size() == 1 ? tr("1 setting") : tr("%1 settings").arg(profile.values.size()));
    b->addWidget(card);
    if (const QString made = madeOn(profile); !made.isEmpty()) {
        b->addSpacing(8);
        auto* origin = new Label(made, Label::Style::Caption, Theme::Role::Text3);
        origin->setWordWrap(true);
        b->addWidget(origin);
    }
    b->addSpacing(16);

    b->addWidget(new Label(tr("Share code"), Label::Style::Caps, Theme::Role::Text3));
    b->addSpacing(8);
    auto* box = new Card(Card::Kind::Sunken, Metrics::RadiusLg);
    auto* bv = new QVBoxLayout(box);
    bv->setContentsMargins(12, 10, 12, 10);
    auto* codeText = new Label({}, Label::Style::Mono, Theme::Role::Text);
    codeText->setObjectName(QStringLiteral("shareCode"));
    codeText->setWordWrap(true);
    bv->addWidget(codeText);
    b->addWidget(box);
    b->addSpacing(6);
    auto* length = new Label({}, Label::Style::Caption, Theme::Role::Text3);
    length->setWordWrap(true);
    b->addWidget(length);
    b->addSpacing(14);
    b->addWidget(new InfoNote(tr("Only the settings above are shared. Paths, keys, your library, play time and warm-up history stay on this PC.")));

    auto* save = new Button(tr("Save file..."), Button::Variant::Secondary, Button::Size::Small, QStringLiteral("download"));
    auto* done = new Button(tr("Done"), Button::Variant::Secondary, Button::Size::Small);
    auto* copy = new Button(tr("Copy code"), Button::Variant::Primary, Button::Size::Small);
    copy->setObjectName(QStringLiteral("copyShareCode"));
    save->setEnabled(!empty);
    copy->setEnabled(!empty);
    d->addButton(save, true);
    d->addButton(done);
    d->addButton(copy);
    QObject::connect(done, &Button::clicked, d, &Dialog::dismiss);

    auto current = std::make_shared<SettingsProfile::Profile>(profile);
    const auto refresh = [current, name, note, codeText, length] {
        current->name = name->text();
        current->note = note->text();
        const QString code = SettingsProfile::toCode(*current);
        codeText->setText(breakableCode(code));
        codeText->setProperty("code", code);
        length->setText(code.size() <= kDiscordLimit ? tr("%1 characters \u00B7 fits in one chat message").arg(code.size())
                                                      : tr("%1 characters \u00B7 too long for one chat message: save a file instead").arg(code.size()));
    };
    refresh();
    QObject::connect(name, &QLineEdit::textChanged, d, refresh);
    QObject::connect(note, &QLineEdit::textChanged, d, refresh);
    QObject::connect(copy, &Button::clicked, d, [copy, codeText] {
        QGuiApplication::clipboard()->setText(codeText->property("code").toString());
        copy->setText(tr("Copied"));
        copy->setIconName(QStringLiteral("check"));
        QTimer::singleShot(1600, copy, [copy] {
            copy->setText(tr("Copy code"));
            copy->setIconName({});
        });
    });
    QObject::connect(save, &Button::clicked, d, [d, current] {
        QString base = current->name.trimmed();
        base.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|]+")), QStringLiteral(" "));
        if (base.isEmpty())
            base = QStringLiteral("XSEmu settings");
        const QString path = QFileDialog::getSaveFileName(d->window(), tr("Save settings"),
                                                          QDir::home().filePath(base + QLatin1Char('.') + QLatin1String(SettingsProfile::kFileSuffix)),
                                                          tr("XSEmu settings (*.%1)").arg(QLatin1String(SettingsProfile::kFileSuffix)));
        if (path.isEmpty())
            return;
        QSaveFile f(path);
        if (f.open(QIODevice::WriteOnly) && f.write(SettingsProfile::toJson(*current)) >= 0 && f.commit())
            d->dismiss();
    });
    d->open();
}

}

void SettingsShare::openForGame(QWidget* window, Services& s, const QString& titleId)
{
    QString title = titleId;
    for (const Game& g : s.library.games()) {
        if (g.titleId() == titleId)
            title = g.title();
    }
    open(window, s, SettingsProfile::fromGame(s.settings, titleId, title), tr("Share %1 settings").arg(title));
}

void SettingsShare::openForDefaults(QWidget* window, Services& s)
{
    open(window, s, SettingsProfile::fromDefaults(s.settings), tr("Share your XSEmu defaults"));
}

void SettingsShare::addSettingsRows(const SettingsKit::Section& sec, Services& s)
{
    sec.caps(tr("Share settings"));
    auto* share = new Button(tr("Share..."), Button::Variant::Secondary, Button::Size::Small);
    share->setObjectName(QStringLiteral("shareDefaults"));
    QObject::connect(share, &Button::clicked, share, [share, &s] { openForDefaults(share->window(), s); });
    sec.row(tr("Share settings"),
            tr("Your emulator defaults as a code to paste in a chat, or a .xsemu-settings file. Paths and keys are never included."), share);
    auto* paste = new Button(tr("Paste code"), Button::Variant::Secondary, Button::Size::Small);
    paste->setToolTip(QStringLiteral("Ctrl+Shift+V"));
    auto* file = new Button(tr("Open file..."), Button::Variant::Secondary, Button::Size::Small);
    QObject::connect(paste, &Button::clicked, paste, [paste, &s] { SettingsImport::fromClipboard(paste->window(), s); });
    QObject::connect(file, &Button::clicked, file, [file, &s] { SettingsImport::chooseFile(file->window(), s); });
    SettingsKit::Row* row = sec.row(tr("Import settings"),
                                    tr("Paste a share code (Ctrl+Shift+V) or open a file, or drop one on the window. You see what would change first."), paste);
    row->addControl(file);
}
