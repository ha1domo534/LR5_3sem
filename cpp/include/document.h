#pragma once

// Текстовый документ: читается с диска, переводится по абзацам через любой
// ITranslator (в том числе цепочку декораторов) и сохраняется в новый файл.

#include <string>
#include <vector>

#include "translator.h"

namespace lr5 {

class TextDocument {
public:
    static TextDocument load(const std::string& path);   // UTF-8, бросает std::runtime_error
    explicit TextDocument(std::vector<std::string> paragraphs);

    [[nodiscard]] TextDocument translated(ITranslator& translator, const LanguagePair& languages) const;
    void save(const std::string& path) const;

    [[nodiscard]] const std::vector<std::string>& paragraphs() const { return paragraphs_; }
    [[nodiscard]] std::size_t bytes() const;

private:
    std::vector<std::string> paragraphs_;   // абзацы разделены пустой строкой
};

}  // namespace lr5
