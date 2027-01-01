#include "system_fonts.h"

#include <dlfcn.h>
#include <fontconfig/fontconfig.h>

#define PACHIRI_FC_FUNCS(X) \
    X(FcPatternCreate) X(FcPatternDestroy) X(FcPatternAddString) X(FcPatternAddInteger) X(FcPatternAddBool) X(FcPatternAddCharSet) \
    X(FcPatternGetString) X(FcPatternGetInteger) X(FcPatternGetBool) X(FcPatternGetCharSet) \
    X(FcCharSetCreate) X(FcCharSetDestroy) X(FcCharSetAddChar) X(FcCharSetHasChar) \
    X(FcConfigSubstitute) X(FcDefaultSubstitute) X(FcFontMatch)

namespace SystemFonts {
namespace {

#define X(fn) decltype(&::fn) p##fn = nullptr;
PACHIRI_FC_FUNCS(X)
#undef X

bool Load() {
    static const bool ok = [] {
        void* h = dlopen("libfontconfig.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!h) return false;
#define X(fn) p##fn = reinterpret_cast<decltype(p##fn)>(dlsym(h, #fn)); if (!p##fn) return false;
        PACHIRI_FC_FUNCS(X)
#undef X
        return true;
    }();
    return ok;
}

} // namespace

bool Find(uint32_t character, bool bold, std::string& file, int& index) {
    if (!Load()) return false;
    FcPattern* want = pFcPatternCreate();
    FcCharSet* chars = pFcCharSetCreate();
    if (!want || !chars) { if (want) pFcPatternDestroy(want); if (chars) pFcCharSetDestroy(chars); return false; }
    pFcCharSetAddChar(chars, character);
    pFcPatternAddCharSet(want, FC_CHARSET, chars);
    pFcPatternAddString(want, FC_FAMILY, reinterpret_cast<const FcChar8*>("sans-serif"));
    pFcPatternAddInteger(want, FC_WEIGHT, bold ? FC_WEIGHT_DEMIBOLD : FC_WEIGHT_REGULAR);
    pFcPatternAddBool(want, FC_SCALABLE, FcTrue);
    pFcPatternAddBool(want, FC_COLOR, FcFalse); // the renderer does not draw the ones in color
    pFcConfigSubstitute(nullptr, want, FcMatchPattern);
    pFcDefaultSubstitute(want);
    FcResult result = FcResultNoMatch;
    FcPattern* font = pFcFontMatch(nullptr, want, &result);
    bool ok = false;
    if (font) { // the most alike one, which does not have to have everything that was asked for
        FcCharSet* has = nullptr;
        FcChar8* path = nullptr;
        FcBool color = FcFalse, scalable = FcFalse;
        pFcPatternGetBool(font, FC_COLOR, 0, &color);
        pFcPatternGetBool(font, FC_SCALABLE, 0, &scalable);
        if (pFcPatternGetCharSet(font, FC_CHARSET, 0, &has) == FcResultMatch && has && pFcCharSetHasChar(has, character) &&
            !color && scalable && pFcPatternGetString(font, FC_FILE, 0, &path) == FcResultMatch && path) {
            file = reinterpret_cast<const char*>(path);
            index = 0;
            pFcPatternGetInteger(font, FC_INDEX, 0, &index);
            ok = true;
        }
        pFcPatternDestroy(font);
    }
    pFcCharSetDestroy(chars);
    pFcPatternDestroy(want);
    return ok;
}

} // namespace SystemFonts
