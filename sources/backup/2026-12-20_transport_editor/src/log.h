// log.h - detailed English log file ptvst.log (previous run kept as ptvst.log.old)
//
// The log lives next to the PTVST.vst3 bundle if that folder is writable,
// otherwise in %LOCALAPPDATA%\PTVST. The environment variable PTVST_LOG_DIR overrides
// the folder (used by the tests). Never call logf from the audio thread.
#pragma once

namespace ptv {

void logf(const char *tag, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
const wchar_t *log_path();      // empty until the first logf
void log_close();               // called from ExitDll

} // namespace ptv
