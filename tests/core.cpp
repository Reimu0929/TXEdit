#include "document.hpp"
#include "storage.hpp"

#include <cassert>
#include <fstream>
#include <iostream>
#include <csignal>
#include <random>
#include <sys/resource.h>
#include <unistd.h>

int main() {
    Document document("A\nかな\n終");
    assert((document.lines() == std::vector<size_t>{0, 2, 9}));
    document.replace(2, 9, "か\nな\n");
    assert(document.text() == "A\nか\nな\n終");
    assert((document.lines() == std::vector<size_t>{0, 2, 6, 10}));
    const auto generation = document.generation();
    document.undo();
    assert(document.text() == "A\nかな\n終");
    assert(!document.dirty());
    document.redo();
    document.mark_saved(generation);
    assert(document.dirty());
    document.mark_saved(document.generation());
    assert(!document.dirty());
    document.replace(1, 2, "");
    assert(document.text() == "Aか\nな\n終");
    assert((document.lines() == std::vector<size_t>{0, 5, 9}));
    document.insert(std::string(1000, 'a'));
    assert(document.size() == 1012);
    assert((graphemes("か\u3099💻👩‍💻") == std::vector<size_t>{0, 6, 10, 21}));
    assert((graphemes("©©") == std::vector<size_t>{0, 2, 4}));
    assert(!valid_text("\xff"));

    Document concurrent("original");
    concurrent.insert("edit");
    const auto in_flight = concurrent.generation();
    concurrent.undo();
    assert(!concurrent.dirty());
    concurrent.mark_saved(in_flight);
    assert(concurrent.dirty());
    concurrent.mark_saved(concurrent.generation());
    assert(!concurrent.dirty());

    std::mt19937 random(70);
    std::string reference;
    Document changing;
    for (int iteration = 0; iteration < 2000; ++iteration) {
        const auto first = random() % (reference.size() + 1);
        const auto last = first + random() % (reference.size() - first + 1);
        const auto value = std::string(random() % 12, 'a') + "\nb";
        reference.replace(first, last - first, value);
        changing.replace(first, last, value);
        assert(changing.text() == reference);
        std::vector<size_t> lines{0};
        for (size_t i = 0; i < reference.size(); ++i)
            if (reference[i] == '\n') lines.push_back(i + 1);
        assert(changing.lines() == lines);
    }

    char directory[] = "/tmp/txedit-test-XXXXXX";
    assert(mkdtemp(directory));
    const auto path = fs::path(directory) / "test.txt";
    const auto recovery = fs::path(directory) / "recovery";
    Snapshot snapshot{path, "下書き\n", 3, 1, 18, 1, 2, {}};
    snapshot.version = save_document(snapshot);
    assert(file_version(path) == snapshot.version);
    assert(read_text(path) == snapshot.text);
    snapshot.text = "未保存";
    save_recovery(recovery, snapshot);
    const auto restored = load_recovery(recovery);
    assert(restored && restored->text == "未保存" && restored->path == path);
    assert(restored->version == snapshot.version && restored->cursor == 3);
    assert(restored->top == 1 && restored->horizontal == 18);
    assert(read_text(path) == "下書き\n");
    {
        std::ofstream file(path);
        file << "external";
    }
    bool rejected = false;
    try { save_document(snapshot); }
    catch (const std::exception&) { rejected = true; }
    assert(rejected && read_text(path) == "external");
    snapshot.version = file_version(path);
    snapshot.text = std::string(1024, 'x');
    struct rlimit previous{};
    assert(getrlimit(RLIMIT_FSIZE, &previous) == 0);
    const struct rlimit short_write{32, previous.rlim_max};
    const auto handler = std::signal(SIGXFSZ, SIG_IGN);
    assert(setrlimit(RLIMIT_FSIZE, &short_write) == 0);
    rejected = false;
    try { save_document(snapshot); }
    catch (const std::exception&) { rejected = true; }
    assert(setrlimit(RLIMIT_FSIZE, &previous) == 0);
    std::signal(SIGXFSZ, handler);
    assert(rejected && read_text(path) == "external");
    for (const auto& entry : fs::directory_iterator(directory))
        assert(entry.path().filename().string().rfind(".txedit-", 0) != 0);
    const auto symbolic = fs::path(directory) / "link.txt";
    fs::create_symlink(path, symbolic);
    rejected = false;
    try { read_text(symbolic); }
    catch (const std::exception&) { rejected = true; }
    assert(rejected);
    fs::remove_all(directory);
    std::cout << "TXEdit core tests passed\n";
}
