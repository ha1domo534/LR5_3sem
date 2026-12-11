#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

#include <gtest/gtest.h>

#include "decorators.h"
#include "document.h"

using namespace lr5;

namespace {

const LanguagePair kEnRu{"en", "ru"};

// Тестовый переводчик: переводит в верхний регистр, считает вызовы и может
// падать заданное число раз.
class FakeTranslator final : public ITranslator {
public:
    int calls = 0;
    int failuresLeft = 0;
    bool retryable = true;
    std::vector<std::string> received;

    std::string translate(const std::string& text, const LanguagePair&) override {
        ++calls;
        received.push_back(text);
        if (failuresLeft > 0) {
            --failuresLeft;
            throw TranslationError("сбой", retryable);
        }
        std::string out = text;
        for (auto& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return out;
    }
    [[nodiscard]] std::string description() const override { return "Fake"; }
};

// Оборачивает FakeTranslator, не передавая владение (для проверки счётчиков).
class Borrow final : public ITranslator {
public:
    explicit Borrow(ITranslator& t) : t_(t) {}
    std::string translate(const std::string& text, const LanguagePair& l) override { return t_.translate(text, l); }
    [[nodiscard]] std::string description() const override { return t_.description(); }

private:
    ITranslator& t_;
};

std::unique_ptr<ITranslator> borrow(ITranslator& t) { return std::make_unique<Borrow>(t); }

// Минимальный HTTP-сервер на 127.0.0.1, отвечающий заранее заданными ответами.
class MockServer {
public:
    explicit MockServer(std::vector<std::pair<int, std::string>> responses) : responses_(std::move(responses)) {
        fd_ = socket(AF_INET, SOCK_STREAM, 0);
        int yes = 1;
        setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        bind(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
        socklen_t len = sizeof addr;
        getsockname(fd_, reinterpret_cast<sockaddr*>(&addr), &len);
        port_ = ntohs(addr.sin_port);
        listen(fd_, 8);
        thread_ = std::thread([this] { serve(); });
    }
    ~MockServer() {
        shutdown(fd_, SHUT_RDWR);
        close(fd_);
        thread_.join();
    }
    [[nodiscard]] std::string url() const { return "http://127.0.0.1:" + std::to_string(port_); }
    std::vector<std::string> requests;

private:
    void serve() {
        for (const auto& [status, body] : responses_) {
            const int client = accept(fd_, nullptr, nullptr);
            if (client < 0) return;
            char buf[4096];
            const auto n = recv(client, buf, sizeof buf - 1, 0);
            std::string request(buf, n > 0 ? static_cast<std::size_t>(n) : 0);
            requests.push_back(request.substr(0, request.find("\r\n")));
            std::ostringstream reply;
            reply << "HTTP/1.1 " << status << " X\r\nContent-Type: application/json\r\nContent-Length: " << body.size()
                  << "\r\nConnection: close\r\n\r\n"
                  << body;
            const auto text = reply.str();
            send(client, text.data(), text.size(), 0);
            close(client);
        }
    }

    std::vector<std::pair<int, std::string>> responses_;
    int fd_ = -1;
    int port_ = 0;
    std::thread thread_;
};

std::string ok(const std::string& translated) {
    return R"({"responseData":{"translatedText":")" + translated + R"(","match":1},"responseStatus":200})";
}

}  // namespace

TEST(LanguagePair, Validation) {
    EXPECT_EQ(LanguagePair::parse("EN", "ru").key(), "en|ru");
    EXPECT_THROW(LanguagePair::parse("eng", "ru"), std::invalid_argument);
    EXPECT_THROW(LanguagePair::parse("en", "en"), std::invalid_argument);
    EXPECT_THROW(LanguagePair::parse("e1", "ru"), std::invalid_argument);
}

TEST(Dictionary, TranslatesWordsKeepingCaseAndPunctuation) {
    DictionaryTranslator d("en|ru", {{"the", "-"}, {"cat", "кот"}, {"sleeps", "спит"}, {"run", "бег"}});
    EXPECT_EQ(d.translate("The cat sleeps, cat runs!", kEnRu), "Кот спит, кот runs!");
    EXPECT_EQ(d.translate("Run", kEnRu), "Бег");
    EXPECT_THROW(d.translate("cat", {"en", "de"}), TranslationError);
}

TEST(Dictionary, LoadsFileFromDisk) {
    auto d = DictionaryTranslator::fromFile("data/dict_en_ru.txt");
    EXPECT_EQ(d->translate("The translator reads a text document.", kEnRu), "Переводчик читает текст документ.");
    EXPECT_THROW(DictionaryTranslator::fromFile("data/нет_такого.txt"), std::runtime_error);
}

TEST(Chunking, SplitsBySentencesWithinLimit) {
    const std::string text = "First sentence here. Second one is longer than that. Third.";
    const auto parts = ChunkingDecorator::split(text, 30);
    std::string joined;
    for (const auto& p : parts) {
        EXPECT_LE(p.size(), 30u);
        joined += p;
    }
    EXPECT_EQ(joined, text);
    EXPECT_EQ(parts.front(), "First sentence here. ");
}

TEST(Chunking, NeverCutsUtf8Characters) {
    const std::string word = "ЯЯЯЯЯЯЯЯЯЯЯЯЯЯЯЯЯЯЯЯ";   // 40 байт без пробелов
    for (const auto& p : ChunkingDecorator::split(word, 9)) {
        EXPECT_LE(p.size(), 9u);
        EXPECT_EQ(p.size() % 2, 0u);
    }
}

TEST(Chunking, TranslatesEveryPartAndKeepsSpacing) {
    FakeTranslator fake;
    ChunkingDecorator chunking(borrow(fake), 16);
    EXPECT_EQ(chunking.translate("one two. three four five six.", kEnRu), "ONE TWO. THREE FOUR FIVE SIX.");
    EXPECT_GT(fake.calls, 1);
    for (const auto& r : fake.received) EXPECT_LE(r.size(), 16u);
}

TEST(Caching, SecondCallDoesNotReachInner) {
    FakeTranslator fake;
    CachingDecorator cache(borrow(fake));
    EXPECT_EQ(cache.translate("hello", kEnRu), "HELLO");
    EXPECT_EQ(cache.translate("hello", kEnRu), "HELLO");
    EXPECT_EQ(cache.translate("hello", {"en", "de"}), "HELLO");
    EXPECT_EQ(fake.calls, 2);
    EXPECT_EQ(cache.hits(), 1u);
    EXPECT_EQ(cache.misses(), 2u);
}

TEST(Retry, RepeatsTemporaryErrorsWithBackoff) {
    FakeTranslator fake;
    fake.failuresLeft = 2;
    std::vector<long long> delays;
    RetryDecorator retry(borrow(fake), 3, std::chrono::milliseconds(100),
                         [&](std::chrono::milliseconds d) { delays.push_back(d.count()); });
    EXPECT_EQ(retry.translate("x", kEnRu), "X");
    EXPECT_EQ(fake.calls, 3);
    EXPECT_EQ(delays, (std::vector<long long>{100, 200}));
}

TEST(Retry, GivesUpAndDoesNotRetryPermanentErrors) {
    FakeTranslator fake;
    fake.failuresLeft = 5;
    RetryDecorator retry(borrow(fake), 3, std::chrono::milliseconds(1), [](auto) {});
    EXPECT_THROW(retry.translate("x", kEnRu), TranslationError);
    EXPECT_EQ(fake.calls, 3);

    FakeTranslator permanent;
    permanent.failuresLeft = 1;
    permanent.retryable = false;
    RetryDecorator once(borrow(permanent), 3, std::chrono::milliseconds(1), [](auto) {});
    EXPECT_THROW(once.translate("x", kEnRu), TranslationError);
    EXPECT_EQ(permanent.calls, 1);
}

TEST(Glossary, ProtectsTermsAndSubstitutesTranslation) {
    FakeTranslator fake;
    GlossaryDecorator glossary(borrow(fake), {{"decorator pattern", "паттерн «Декоратор»"}, {"API", "API"}});
    EXPECT_EQ(glossary.translate("use the Decorator Pattern with api", kEnRu), "USE THE паттерн «Декоратор» WITH API");
    EXPECT_EQ(fake.received.back(), "use the {0} with {1}");
    EXPECT_EQ(glossary.translate("rapid", kEnRu), "RAPID");   // не целое слово — не термин
}

TEST(Logging, WritesOneLinePerCallIncludingErrors) {
    FakeTranslator fake;
    std::ostringstream log;
    LoggingDecorator logging(borrow(fake), log);
    logging.translate("abc", kEnRu);
    fake.failuresLeft = 1;
    EXPECT_THROW(logging.translate("de", kEnRu), TranslationError);
    const auto text = log.str();
    EXPECT_NE(text.find("[1] en|ru 3 Б -> 3 Б"), std::string::npos);
    EXPECT_NE(text.find("[2] en|ru 2 Б: ОШИБКА сбой"), std::string::npos);
}

TEST(Decorators, ComposeInAnyOrderAndDescribeChain) {
    auto chain = std::make_unique<CachingDecorator>(std::make_unique<ChunkingDecorator>(
        std::make_unique<DictionaryTranslator>("en|ru", std::map<std::string, std::string>{{"cat", "кот"}}), 64));
    EXPECT_EQ(chain->description(), "Cache(Chunking≤64(Dictionary[en|ru, 1 слов]))");
    EXPECT_EQ(chain->translate("cat. cat.", kEnRu), "кот. кот.");
    EXPECT_THROW(ChunkingDecorator(nullptr, 64), std::invalid_argument);
}

TEST(MyMemory, ParsesResponsesAndEscapes) {
    EXPECT_EQ(MyMemoryTranslator::parseResponse(ok(R"(Привет, \"мир\"\n)")),
              "Привет, \"мир\"\n");
    try {
        MyMemoryTranslator::parseResponse(R"({"responseData":{"translatedText":""},"responseStatus":"403","responseDetails":"INVALID LANGUAGE PAIR"})");
        FAIL();
    } catch (const TranslationError& e) {
        EXPECT_FALSE(e.retryable());
        EXPECT_NE(std::string(e.what()).find("INVALID LANGUAGE PAIR"), std::string::npos);
    }
    EXPECT_THROW(MyMemoryTranslator::parseResponse("<html>"), TranslationError);
    EXPECT_EQ(MyMemoryTranslator::urlEncode("a b&ж"), "a%20b%26%D0%B6");
}

TEST(MyMemory, TalksToLocalMockServer) {
    MockServer server({{200, ok("Привет, мир")}, {503, "busy"}, {200, ok("Ещё раз")}});
    auto api = std::make_unique<MyMemoryTranslator>(server.url(), 5);
    EXPECT_EQ(api->translate("Hello, world", kEnRu), "Привет, мир");

    RetryDecorator retry(std::move(api), 2, std::chrono::milliseconds(1), [](auto) {});
    EXPECT_EQ(retry.translate("Again", kEnRu), "Ещё раз");   // 503 -> повтор -> 200
    ASSERT_EQ(server.requests.size(), 3u);
    EXPECT_EQ(server.requests[0], "GET /get?q=Hello%2C%20world&langpair=en%7Cru HTTP/1.1");
}

TEST(MyMemory, RejectsTooLongRequestsAndBadUrls) {
    MyMemoryTranslator api("http://127.0.0.1:9", 1);
    EXPECT_THROW(api.translate(std::string(501, 'a'), kEnRu), TranslationError);
    EXPECT_THROW(MyMemoryTranslator("ftp://x"), std::invalid_argument);
    try {
        api.translate("hello", kEnRu);   // порт закрыт — сетевая ошибка, её можно повторить
        FAIL();
    } catch (const TranslationError& e) {
        EXPECT_TRUE(e.retryable());
    }
}

TEST(Document, RoundTripThroughDisk) {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / "lr5_test_doc";
    fs::create_directories(dir);
    {
        std::ofstream(dir / "in.txt") << "first line\nsecond line\r\n\n\nnext paragraph\n";
    }
    const auto doc = TextDocument::load((dir / "in.txt").string());
    ASSERT_EQ(doc.paragraphs().size(), 2u);
    EXPECT_EQ(doc.paragraphs()[0], "first line\nsecond line");

    FakeTranslator fake;
    doc.translated(fake, kEnRu).save((dir / "out.txt").string());
    std::ifstream in(dir / "out.txt");
    std::stringstream ss;
    ss << in.rdbuf();
    EXPECT_EQ(ss.str(), "FIRST LINE\nSECOND LINE\n\nNEXT PARAGRAPH\n");
    { std::ofstream(dir / "empty.txt") << "\n \n"; }
    EXPECT_THROW(TextDocument::load((dir / "empty.txt").string()), std::runtime_error);
    fs::remove_all(dir);
}
