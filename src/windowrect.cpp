#include "windowrect.h"

#include <algorithm>
#include "theme.h"

namespace windowrect {

RECT Quake(const RECT& work, int widthDip, int heightDip, UINT dpi) {
    const int availableWidth = std::max(1L, work.right - work.left);
    const int availableHeight = std::max(1L, work.bottom - work.top);
    const int width = widthDip > 0 ? std::clamp(MulDiv(widthDip, static_cast<int>(dpi), 96),
        std::min(theme::Scale(theme::kQuakeMinWidth, dpi), availableWidth), availableWidth) : availableWidth;
    const int height = heightDip > 0 ? std::clamp(MulDiv(heightDip, static_cast<int>(dpi), 96),
        std::min(theme::Scale(theme::kQuakeMinHeight, dpi), availableHeight), availableHeight) : std::max(1, availableHeight / 2);
    const int left = work.left + (availableWidth - width) / 2;
    return RECT{left, work.top, left + width, work.top + height};
}

RECT ClampToWork(const RECT& window, const RECT& work, int margin) {
    const int workWidth = std::max(1, static_cast<int>(work.right - work.left));
    const int workHeight = std::max(1, static_cast<int>(work.bottom - work.top));
    int width = std::max(1, static_cast<int>(window.right - window.left));
    int height = std::max(1, static_cast<int>(window.bottom - window.top));
    width = std::min(width, std::max(1, workWidth - margin));
    height = std::min(height, std::max(1, workHeight - margin));

    int left = static_cast<int>(window.left);
    int top = static_cast<int>(window.top);
    left = std::clamp(left, static_cast<int>(work.left),
                      std::max(static_cast<int>(work.left), static_cast<int>(work.right) - width));
    top = std::clamp(top, static_cast<int>(work.top),
                     std::max(static_cast<int>(work.top), static_cast<int>(work.bottom) - height));

    RECT result{left, top, left + width, top + height};
    return result;
}

}  // namespace windowrect
