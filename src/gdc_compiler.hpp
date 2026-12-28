// GDC+ compiler for the GD Code+ Geode mod.
// Standalone C++17 port of /workspace/gdc-plus/gdcplus.py (GDC+ 1.0.0 by Shene Khalil).
// No dependencies other than the C++ standard library.
#pragma once

#include <string>

namespace gdc {

struct CompileResult {
    bool ok = false;
    std::string errorMessage;   // empty when ok
    int errorLine = 0;          // 1-based, 0 when ok
    int errorCol = 0;           // 1-based, 0 when ok
    std::string levelName;      // name from the level header (default "GDC+ Level")
    std::string headerString;   // level header, without the trailing ';'
    std::string objectsString;  // only the "1,<id>,2,<x>,3,<y>,...;" object entries
    std::string fullLevelString;// headerString + ";" + objectsString
    int objectCount = 0;        // blocks / objects (excluding triggers)
    int triggerCount = 0;       // triggers
    int groupCount = 0;         // distinct GDC+ groups

    int totalCount() const { return objectCount + triggerCount; }

    // "GDC+ error at line L, column C: message" (same shape as the Python compiler)
    std::string formattedError() const;
};

// Compile GDC+ source code into Geometry Dash 2.2 / 2.2091 level data.
CompileResult compile(const std::string& source);

}  // namespace gdc
