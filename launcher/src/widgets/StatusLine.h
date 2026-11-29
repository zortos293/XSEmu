#pragma once

#include "theme/Theme.h"

#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>

// A result in a row (Recent runs, a runner's state): a filled glyph in the tone's colour and the text
// in the same colour. Accent reads as "in progress" and spins its refresh glyph.
//   new StatusLine(QStringLiteral("Failed · exit code 1"), Theme::Tone::Danger);
class StatusLine : public QWidget {
    Q_OBJECT
public:
    explicit StatusLine(const QString& text = {}, Theme::Tone tone = Theme::Tone::Neutral, QWidget* parent = nullptr);
    void set(const QString& text, Theme::Tone tone);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return {40, 20}; }

    static QString glyph(Theme::Tone tone);

protected:
    void paintEvent(QPaintEvent*) override;
    void showEvent(QShowEvent*) override;
    void hideEvent(QHideEvent*) override;

private:
    void syncSpin();

    QString m_text;
    Theme::Tone m_tone;
    QTimer m_frame;
    QElapsedTimer m_clock;
};
