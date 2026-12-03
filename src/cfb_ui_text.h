/* Port UI text for code outside the launcher (in-game online overlay, window title): active only when text_language is pt-BR. */
#ifndef CFB_UI_TEXT_H
#define CFB_UI_TEXT_H

#include <stddef.h>

#ifdef __cplusplus
#include <string>
extern "C" {
#endif

const char *cfb_ui_text(const char *english);
size_t cfb_ui_text_value(const char *english, char *out, size_t out_size);
void cfb_ui_text_load_language(const char *settings_file);

#ifdef __cplusplus
}

inline std::string CfbUiTextValue(const std::string &english) {
    const size_t length = cfb_ui_text_value(english.c_str(), nullptr, 0);
    std::string text(length, '\0');
    cfb_ui_text_value(english.c_str(), text.data(), length + 1);
    return text;
}
#endif

#endif
