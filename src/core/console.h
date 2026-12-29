#pragma once

#include "core/common.h"

// Console and stdio helpers for the GUI-subsystem executable. When AstraDesk runs as
// a CLI it borrows the parent console (AttachConsole) or writes to the inherited
// pipe handles, always as UTF-8 bytes to pipes and as Unicode to console windows.
namespace astra::con {

enum class Stream { Out, Err };

bool Write(Stream s, std::string_view utf8);
void Out(std::string_view utf8);
void Err(std::string_view utf8);
void OutLine(std::string_view utf8 = {});
void ErrLine(std::string_view utf8 = {});
void Flush();

/// True when output goes to a console window (not a pipe or file).
bool OutIsConsole();

/// True only if the reader of a byte-mode stdout pipe has disconnected.
bool OutputPipeClosed();

/// Reads one line from stdin (UTF-8 bytes, "\r\n" stripped). nullopt at end of input.
/// Oversized lines are drained through the next newline before reporting the error.
std::optional<std::string> ReadLine(size_t limit, bool& tooLong);

}  // namespace astra::con
