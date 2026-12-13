#include "UiKit.h"

#include <IModSDK.h>

ImFont* Kit::Font(Weight p_Weight) {
    switch (p_Weight) {
        case Weight::Light: return SDK()->GetImGuiLightFont();
        case Weight::Medium: return SDK()->GetImGuiMediumFont();
        case Weight::Bold: return SDK()->GetImGuiBoldFont();
        case Weight::Black: return SDK()->GetImGuiBlackFont();
        default: return SDK()->GetImGuiRegularFont();
    }
}
