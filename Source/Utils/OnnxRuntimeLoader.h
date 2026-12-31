#pragma once

#if defined(_WIN32)
#include <string>
#endif

namespace OnnxRuntimeLoader
{
    // Loads the onnxruntime.dll beside this module (Windows only).
    void ensureLoadedFromLocalDirectory();

#if defined(_WIN32)
    // An export of that copy, never of another onnxruntime.dll such as the one
    // in System32. Null if it is not loaded.
    void *getSymbol(const char *name);
    // Why it is not loaded; empty if it is.
    std::wstring getLoadError();
#endif
}
