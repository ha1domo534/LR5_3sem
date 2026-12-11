#include <chrono>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <string>

#include "decorators.h"
#include "document.h"

namespace {

struct Options {
    std::string input = "data/input_en.txt";
    std::string output = "data/output_ru.txt";
    std::string from = "en";
    std::string to = "ru";
    std::string engine = "dict";
    std::string dict = "data/dict_en_ru.txt";
    std::string glossary = "data/glossary.txt";
    std::string log = "data/translator.log";
    std::size_t chunk = 450;
    int retries = 3;
};

Options parse(int argc, char** argv) {
    Options o;
    std::map<std::string, std::string*> text{{"-i", &o.input},        {"-o", &o.output},       {"--from", &o.from},
                                             {"--to", &o.to},         {"--engine", &o.engine}, {"--dict", &o.dict},
                                             {"--glossary", &o.glossary}, {"--log", &o.log}};
    for (int i = 1; i < argc; ++i) {
        const std::string key = argv[i];
        if (i + 1 >= argc) throw std::invalid_argument("нет значения для " + key);
        const std::string value = argv[++i];
        if (auto it = text.find(key); it != text.end()) {
            *it->second = value;
        } else if (key == "--chunk") {
            const long n = std::stol(value);
            if (n < 16 || n > static_cast<long>(lr5::MyMemoryTranslator::kMaxRequestBytes))
                throw std::invalid_argument("--chunk: от 16 до 500 байт");
            o.chunk = static_cast<std::size_t>(n);
        } else if (key == "--retries") {
            o.retries = std::stoi(value);
            if (o.retries < 1 || o.retries > 10) throw std::invalid_argument("--retries: от 1 до 10");
        } else {
            throw std::invalid_argument("неизвестный параметр " + key);
        }
    }
    if (o.engine != "dict" && o.engine != "api") throw std::invalid_argument("--engine: dict или api");
    if (o.input == o.output) throw std::invalid_argument("входной и выходной файлы совпадают");
    return o;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const Options o = parse(argc, argv);
        const auto languages = lr5::LanguagePair::parse(o.from, o.to);
        std::ofstream log(o.log, std::ios::app);
        if (!log) throw std::runtime_error("не удалось открыть журнал " + o.log);

        // Сборка цепочки: конкретный компонент оборачивается декораторами.
        std::unique_ptr<lr5::ITranslator> translator;
        if (o.engine == "api") {
            translator = std::make_unique<lr5::MyMemoryTranslator>();
            translator = std::make_unique<lr5::RetryDecorator>(std::move(translator), o.retries,
                                                               std::chrono::milliseconds(500));
        } else {
            translator = lr5::DictionaryTranslator::fromFile(o.dict);
        }
        translator = std::make_unique<lr5::ChunkingDecorator>(std::move(translator), o.chunk);
        translator = std::make_unique<lr5::GlossaryDecorator>(std::move(translator),
                                                              lr5::GlossaryDecorator::loadTerms(o.glossary));
        translator = std::make_unique<lr5::LoggingDecorator>(std::move(translator), log);
        auto cache = std::make_unique<lr5::CachingDecorator>(std::move(translator));
        auto* cacheView = cache.get();
        translator = std::move(cache);

        const auto document = lr5::TextDocument::load(o.input);
        std::cout << "Цепочка: " << translator->description() << "\n";
        std::cout << "Документ " << o.input << ": " << document.paragraphs().size() << " абзацев, "
                  << document.bytes() << " байт\n";

        const auto result = document.translated(*translator, languages);
        result.save(o.output);

        std::cout << "Перевод " << languages.key() << " сохранён в " << o.output << " (" << result.bytes()
                  << " байт)\n";
        std::cout << "Кэш: попаданий " << cacheView->hits() << ", промахов " << cacheView->misses() << "\n";
        std::cout << "Журнал запросов: " << o.log << "\n\n";
        for (std::size_t i = 0; i < result.paragraphs().size(); ++i)
            std::cout << document.paragraphs()[i] << "\n  => " << result.paragraphs()[i] << "\n\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "Ошибка: " << e.what() << "\n";
        return 1;
    }
}
