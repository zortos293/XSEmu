#pragma once

class QApplication;

// Mouse-wheel notches in every scroll area glide instead of jumping: each notch adds to where the
// view is heading and the view eases there. Touchpads and other pixel-precise devices already scroll
// smoothly and pass through untouched, as does anything with a modifier held.
namespace SmoothScroll {
void install(QApplication& app);
}
