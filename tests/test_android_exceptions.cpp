// Android Geode 6.2.0 exception-hook regression tests.
//
// Geode hooks __cxxabiv1::__class_type_info::can_catch on Android and its
// canCatchImpl reads the first pointer-sized word of the thrown object as a
// vtable pointer. A non-polymorphic throw (plain struct, no vtable) SIGSEGVs
// inside that hook before catch (...) can run.
//
// These tests compile the crash cases from GD Code+ v1.0.0–v1.2.0 and require
// that gdc::compile never throws. If an exception did escape, the handler
// simulates canCatchImpl by dereferencing the first word of a dummy object.
#include "gdc_compiler.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

static int failures = 0;
static int checks = 0;

static void check(bool cond, const std::string& what) {
    checks++;
    if (!cond) {
        failures++;
        std::cout << "FAIL: " << what << "\n";
    } else {
        std::cout << "ok:   " << what << "\n";
    }
}

static std::string readFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// Mirrors Geode 6.2.0 AndroidExceptionFix.cpp canCatchImpl:
//   auto vtable = *(intptr_t*)adjustedPtr;
// A non-polymorphic thrown struct has no vtable, so this load is the crash.
static void simulateCanCatchVtableDeref(void* thrownObject) {
    if (!thrownObject) {
        check(false, "can_catch simulation received a null thrown object");
        return;
    }
    volatile intptr_t vtableWord = *reinterpret_cast<intptr_t*>(thrownObject);
    (void)vtableWord;
    check(false, "compile threw; Android can_catch would dereference a vtable here");
}

static gdc::CompileResult compileNoThrow(const std::string& source, const std::string& what) {
    try {
        return gdc::compile(source);
    } catch (std::exception& e) {
        simulateCanCatchVtableDeref(&e);
        check(false, what + " threw std::exception: " + e.what());
    } catch (...) {
        // A non-polymorphic throw cannot be bound to a typed handler. On
        // Android the can_catch hook would already have crashed. Record it.
        int dummy = 0;
        simulateCanCatchVtableDeref(&dummy);
        check(false, what + " threw an unknown / non-polymorphic exception");
    }
    gdc::CompileResult r;
    r.ok = false;
    r.errorMessage = "threw";
    return r;
}

static bool compilerSourceHasThrow() {
    for (const char* path : {"src/gdc_compiler.cpp", "../src/gdc_compiler.cpp",
                             "/agent/repos/GDC-for-geode/src/gdc_compiler.cpp"}) {
        std::ifstream f(path);
        if (!f) continue;
        std::string line;
        while (std::getline(f, line)) {
            auto code = line;
            auto comment = code.find("//");
            if (comment != std::string::npos) code.resize(comment);
            if (code.find("throw") != std::string::npos) return true;
        }
        return false;
    }
    return true;
}

int main() {
    check(!compilerSourceHasThrow(), "src/gdc_compiler.cpp contains no throw statements");

    {
        auto r = compileNoThrow("block(0, 0)\nspike(1, 0);", "syntax error");
        check(!r.ok && r.errorMessage.find("';'") != std::string::npos,
              "syntax error returns a compile error without throwing: " + r.formattedError());
    }
    {
        auto r = compileNoThrow("block(q, 0);", "unknown name");
        check(!r.ok && r.errorMessage == "unknown name 'q'",
              "unknown name returns a compile error without throwing: " + r.formattedError());
    }
    {
        auto r = compileNoThrow(
            "fn inner(a) { return a * 2; }\n"
            "fn outer(x) { return inner(x) + 1; }\n"
            "block(outer(3), 0);\n",
            "nested fn return");
        check(r.ok && r.objectCount == 1 && r.objectsString.find("2,225,3,15;") != std::string::npos,
              "nested fn return compiles without throwing");
        auto top = compileNoThrow("block(0, 0); return; block(1, 0);", "top-level return");
        check(top.ok && top.objectCount == 1, "top-level return ends the program without throwing");
        auto grouped = compileNoThrow(
            "fn place() { group glow { block(1, 1); return; spike(2, 1); } }\n"
            "place();\n",
            "return inside group in fn");
        check(grouped.ok && grouped.objectCount == 1,
              "return inside a group still unwinds group state without throwing");
    }
    {
        auto r = compileNoThrow("for i in 0..40001 { block(0, 0); }", "40001 objects");
        check(!r.ok && r.errorMessage.find("too many objects") != std::string::npos,
              ">40,000 objects returns a compile error without throwing: " + r.formattedError());
    }
    {
        std::string chess;
        for (const char* path : {"examples/chess.GDC", "../examples/chess.GDC",
                                 "/agent/repos/GDC-for-geode/examples/chess.GDC"}) {
            chess = readFile(path);
            if (!chess.empty()) break;
        }
        check(!chess.empty(), "examples/chess.GDC can be read");
        auto r = compileNoThrow(chess, "examples/chess.GDC");
        check(r.ok, "examples/chess.GDC compiles without throwing: " + r.formattedError());
        check(r.ok && r.objectCount + r.triggerCount == 3166,
              "examples/chess.GDC still emits 3166 objects & triggers");
        check(r.ok && r.objectCount > 0 && r.triggerCount > 0,
              "examples/chess.GDC object/trigger counts stay non-zero");
        check(r.ok && r.groupCount == 1026, "examples/chess.GDC still emits 1026 groups");
    }
    {
        auto r = compileNoThrow("level \"x\" { bg: #12; }\nblock(0, 0);\n", "invalid #12 color");
        check(!r.ok && r.errorMessage.find("color") != std::string::npos,
              "invalid hex #12 returns a compile error without throwing: " + r.formattedError());
        auto rgba = compileNoThrow("level \"c\" { bg: #F00A; ground: #11223344; }\nblock(0, 0);\n", "#RGBA / #RRGGBBAA");
        check(rgba.ok, "#RGBA and #RRGGBBAA compile without throwing: " + rgba.formattedError());
        auto comments = compileNoThrow("# comment\n## heading\nblock(0, 0);\n", "# comments");
        check(comments.ok && comments.objectCount == 1, "# comments compile without throwing: " + comments.formattedError());
        auto fenced = compileNoThrow("```gdc\nblock(0, 0);\n```\n", "markdown fence");
        check(fenced.ok && fenced.objectCount == 1, "Markdown fences compile without throwing: " + fenced.formattedError());
    }

    std::cout << "\n" << (checks - failures) << "/" << checks << " checks passed\n";
    return failures ? 1 : 0;
}
