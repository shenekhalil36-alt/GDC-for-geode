// GDC+ C++ compiler tests. Build & run:
//   g++ -std=c++20 -Isrc tests/test_compiler.cpp src/gdc_compiler.cpp -o /tmp/test_compiler && /tmp/test_compiler
// Parity: each example is compiled by the reference Python compiler (gdcplus.py) and compared byte for byte.
#include "gdc_compiler.hpp"

#include <zlib.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#ifndef GDC_PLUS_DIR
#define GDC_PLUS_DIR "/workspace/gdc-plus"
#endif

static int failures = 0;
static int checks = 0;

static std::string readFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { std::cerr << "cannot read " << path << "\n"; std::exit(2); }
    std::stringstream ss; ss << f.rdbuf();
    return ss.str();
}

static void check(bool cond, const std::string& what) {
    checks++;
    if (!cond) { failures++; std::cout << "FAIL: " << what << "\n"; }
    else std::cout << "ok:   " << what << "\n";
}

static std::string pythonCompile(const std::string& file, const std::string& out) {
    std::string cmd = std::string("python3 ") + GDC_PLUS_DIR + "/gdcplus.py compile '" + file + "' -o '" + out + "' -q";
    if (std::system(cmd.c_str()) != 0) { std::cerr << "python compile failed for " << file << "\n"; std::exit(2); }
    return readFile(out);
}

static std::string objectsOf(const gdc::CompileResult& r) {
    auto pos = r.fullLevelString.find(';');
    return pos == std::string::npos ? "" : r.fullLevelString.substr(pos + 1);
}

static std::string gzipCompress(const std::string& raw) {
    z_stream strm{};
    if (deflateInit2(&strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) return {};
    strm.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(raw.data()));
    strm.avail_in = static_cast<uInt>(raw.size());
    std::string out;
    char buf[4096];
    int ret = Z_OK;
    do {
        strm.next_out = reinterpret_cast<Bytef*>(buf);
        strm.avail_out = sizeof(buf);
        ret = deflate(&strm, Z_FINISH);
        if (ret != Z_OK && ret != Z_STREAM_END) { deflateEnd(&strm); return {}; }
        out.append(buf, sizeof(buf) - strm.avail_out);
    } while (ret != Z_STREAM_END);
    deflateEnd(&strm);
    return out;
}

static std::string gzipDecompress(const std::string& gz) {
    z_stream strm{};
    if (inflateInit2(&strm, 15 + 32) != Z_OK) return {};
    strm.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(gz.data()));
    strm.avail_in = static_cast<uInt>(gz.size());
    std::string out;
    char buf[4096];
    int ret = Z_OK;
    do {
        strm.next_out = reinterpret_cast<Bytef*>(buf);
        strm.avail_out = sizeof(buf);
        ret = inflate(&strm, Z_NO_FLUSH);
        if (ret != Z_OK && ret != Z_STREAM_END) { inflateEnd(&strm); return {}; }
        out.append(buf, sizeof(buf) - strm.avail_out);
    } while (ret != Z_STREAM_END);
    inflateEnd(&strm);
    return out;
}

static std::string base64UrlEncode(const std::string& raw) {
    static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    int val = 0, valb = -6;
    for (unsigned char c : raw) {
        val = (val << 8) + c;
        valb += 8;
        while (valb >= 0) {
            out.push_back(kTable[(val >> valb) & 0x3F]);
            valb -= 6;
        }
    }
    if (valb > -6) out.push_back(kTable[((val << 8) >> (valb + 8)) & 0x3F]);
    while (out.size() % 4) out.push_back('=');
    return out;
}

static std::string base64UrlDecode(std::string in) {
    for (char& c : in) {
        if (c == '-') c = '+';
        else if (c == '_') c = '/';
    }
    while (in.size() % 4) in.push_back('=');
    static constexpr int kDec[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1
    };
    std::string out;
    int val = 0, valb = -8;
    for (unsigned char c : in) {
        if (c == '=') break;
        if (c > 127 || kDec[c] == -1) return {};
        val = (val << 6) + kDec[c];
        valb += 6;
        if (valb >= 0) {
            out.push_back(char((val >> valb) & 0xFF));
            valb -= 8;
        }
    }
    return out;
}

int main() {
    const std::string root = GDC_PLUS_DIR;
    struct Expect { const char* name; int objects; int triggers; int groups; };
    std::vector<Expect> examples = {
        {"neon_staircase", 66, 2, 1},
        {"pulse_arena", 98, 11, 3},
        {"trigger_showcase", 76, 13, 4},
        {"wave_corridor", 130, 4, 1},
    };
    bool haveExamples = std::ifstream(root + "/examples/neon_staircase.gdc").good() &&
                        std::ifstream(root + "/gdcplus.py").good();
    if (!haveExamples) {
        std::cout << "skip: GDC+ reference examples not found at " << root << "\n";
    } else for (auto& ex : examples) {
        std::string file = root + "/examples/" + ex.name + ".gdc";
        auto r = gdc::compile(readFile(file));
        std::string py = pythonCompile(file, std::string("/tmp/gdc_py_") + ex.name + ".txt");
        check(r.ok, std::string(ex.name) + " compiles");
        check(r.ok && r.fullLevelString == py, std::string(ex.name) + " full level string == gdcplus.py (" + std::to_string(py.size()) + " chars)");
        check(r.headerString + ";" + r.objectsString == r.fullLevelString, std::string(ex.name) + " header + objects == full");
        check(r.objectsString == objectsOf(r), std::string(ex.name) + " objectsString is everything after the header");
        check(r.objectCount == ex.objects && r.triggerCount == ex.triggers && r.groupCount == ex.groups,
              std::string(ex.name) + " counts " + std::to_string(r.objectCount) + " objects, " + std::to_string(r.triggerCount) +
              " triggers, " + std::to_string(r.groupCount) + " groups");
    }

    // coordinates: 1 grid unit = 30 GD units, centred
    {
        auto r = gdc::compile("block(0, 0); spike(1, 0);");
        check(r.ok && r.objectsString == "1,1,2,15,3,15;1,8,2,45,3,15;", "block(0,0) -> (15,15), spike(1,0) -> (45,15)");
        check(r.levelName == "GDC+ Level", "default level name");
    }
    // variables, math, assignment
    {
        auto r = gdc::compile("let x = 2; x = x * 3 + 1; let y = x % 4; block(x, y);");
        check(r.ok && r.objectsString == "1,1,2,225,3,105;", "let / assignment / modulo");
        auto d = gdc::compile("block(7 / 2, 9 % 4);");
        check(d.ok && d.objectsString == "1,1,2,120,3,45;", "division keeps fractions");
        auto m = gdc::compile("block(round(2.5), round(-2.5)); block(floor(-1.5), ceil(1.2)); block(abs(-3), sqrt(16));");
        check(m.ok && m.objectsString == "1,1,2,105,3,-75;1,1,2,-45,3,75;1,1,2,105,3,135;", "round/floor/ceil/abs/sqrt");
    }
    // loops
    {
        auto r = gdc::compile("for i in 0..4 { block(i, 0); }");
        int n = 0; for (char c : r.objectsString) if (c == ';') n++;
        check(r.ok && n == 4 && r.objectCount == 4, "for i in 0..4 places 4 blocks (end exclusive)");
        auto b = gdc::compile("for i in 3..0 { block(i, 0); }");
        check(b.ok && b.objectCount == 3, "descending range counts down");
    }
    // if / else if / else
    {
        auto r = gdc::compile("let x = 5; if x > 10 { spike(0, 0); } else if x > 3 { block(1, 0); } else { coin(0, 0); }");
        check(r.ok && r.objectsString == "1,1,2,45,3,15;", "else if branch chosen");
    }
    // functions and return
    {
        auto r = gdc::compile("fn dbl(a) { return a * 2; } fn col(x, h) { for i in 0..h { block(x, i); } } col(dbl(2), 3);");
        check(r.ok && r.objectCount == 3 && r.objectsString.find("2,135,3,15;") != std::string::npos, "functions, return values, calls");
    }
    // groups, nested groups, group references before declaration
    {
        auto r = gdc::compile("move(at: 1, group: later, dy: 1); group glow { block(1, 1); group inner { spike(2, 1); } } group later { coin(3, 3); }");
        check(r.ok && r.groupCount == 3, "three groups counted");
        check(r.ok && r.objectsString.find("1,1,2,45,3,45,57,1;") != std::string::npos, "group glow gets id 1 (declared first in source order)");
        check(r.ok && r.objectsString.find("1,8,2,75,3,45,57,1.2;") != std::string::npos, "nested group gets both ids 1.2");
        check(r.ok && r.objectsString.find("51,3,") != std::string::npos, "group referenced before declaration reuses its declared id");
    }
    // every trigger id
    {
        auto r = gdc::compile(
            "move(at: 1, group: g);\nalpha(at: 2, group: g);\npulse(at: 3, target: bg);\ntoggle(at: 4, group: g);\n"
            "rotate(at: 5, group: g);\nshake(at: 6);\ncolor_trigger(at: 7, channel: bg, color: #fff);\nspawn(at: 8, group: g);\nzoom(at: 9);");
        bool all = r.ok && r.triggerCount == 9 && r.objectCount == 0;
        for (int id : {901, 1007, 1006, 1049, 1346, 1520, 899, 1268, 1913}) {
            if (r.objectsString.find("1," + std::to_string(id) + ",2,") == std::string::npos) all = false;
        }
        check(all, "all 9 triggers emit their GD trigger ids");
        check(r.ok && r.objectsString.find("3,345,") != std::string::npos, "triggers default to row y = 11 (GD y 345)");
    }
    // spawn chaining marks grouped triggers spawn-triggered
    {
        auto r = gdc::compile("group later { rotate(at: 4, group: g, deg: 90); } spawn(at: 2, group: later);");
        check(r.ok && r.objectsString.find(",62,1") != std::string::npos, "spawn-targeted group makes its triggers spawn-triggered (key 62)");
    }
    // level header settings
    {
        auto r = gdc::compile("level \"Fast\" { speed: 2x; bg: #112233; song: 4; color2: #010203; } block(0, 0);");
        check(r.ok && r.levelName == "Fast", "level name from header");
        check(r.ok && r.headerString.find("1_17_2_34_3_51_") != std::string::npos, "bg colour in header");
        check(r.ok && r.headerString.find("kA4,2") != std::string::npos, "speed 2x -> kA4,2");
        check(r.ok && r.headerString.find("kA1,4") != std::string::npos, "song -> kA1,4");
        check(r.ok && r.headerString.find("_6_2_7_1") != std::string::npos, "color2 channel in header");
        check(r.ok && r.fullLevelString.find(';') != std::string::npos, "full level string has a header/object separator");
        check(r.ok && r.headerString.rfind("kS38,", 0) == 0, "header starts with kS38");
    }
    // chess-engine style header: custom dark BG must be present so GD does not
    // fall back to the default blue background.
    {
        auto r = gdc::compile("level \"GDC+ Chess Engine\" { speed: 1x; bg: #1A120C; ground: #2A1C12; }\n"
                              "block(0, 0);\nmove(at: 1, group: 1, dy: 1);\n");
        check(r.ok && r.objectCount == 1 && r.triggerCount == 1, "chess-style snippet compiles blocks and triggers");
        check(r.ok && r.headerString.find("1_26_2_18_3_12_") != std::string::npos, "custom bg #1A120C is written into kS38");
        check(r.ok && r.objectsString.find("1,1,2,15,3,15;") != std::string::npos, "chess-style snippet emits a block");
        check(r.ok && r.objectsString.find("1,901,2,") != std::string::npos, "chess-style snippet emits a move trigger");
        auto packed = base64UrlEncode(gzipCompress(r.fullLevelString));
        check(packed.rfind("H4sI", 0) == 0, "compressed local level string starts with H4sI");
        check(gzipDecompress(base64UrlDecode(packed)) == r.fullLevelString, "gzip+url-safe-base64 round-trips the chess-style level string");
    }
    // errors carry line and column
    {
        auto r = gdc::compile("block(0, 0);\nspike(1, 0)\nblock(2, 0);");
        check(!r.ok && r.errorLine == 3 && r.errorMessage.find("';'") != std::string::npos, "missing semicolon reported on line 3: " + r.formattedError());
        auto u = gdc::compile("block(0, 0);\n\nblock(q, 0);");
        check(!u.ok && u.errorLine == 3 && u.errorCol == 7 && u.errorMessage == "unknown name 'q'", "unknown name line/column: " + u.formattedError());
        auto z = gdc::compile("block(1 / 0, 0);");
        check(!z.ok && z.errorMessage == "division by zero", "division by zero");
        auto b = gdc::compile("for i in 0..3 {\n block(i, 0);\n");
        check(!b.ok && b.errorMessage.find("unclosed") != std::string::npos, "unclosed block");
        auto c = gdc::compile("let x = @;");
        check(!c.ok && c.errorCol == 9, "unexpected character column");
        auto e = gdc::compile("");
        check(e.ok && e.totalCount() == 0 && e.objectsString.empty(), "empty program compiles to an empty level");
    }

    std::cout << "\n" << (checks - failures) << "/" << checks << " checks passed\n";
    return failures ? 1 : 0;
}
