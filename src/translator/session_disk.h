// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The disk form of one session entry (TranslatorSession::Impl::Entry): a header and the data fields.
#pragma once

#include "translator_internal.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace hotc::detail
{

// The version of the disk form. Change it when the form or a serialized struct changes.
inline constexpr uint32_t kSessionDiskVersion = 2;

// A file is valid only for the same values of all fields. deserialize_entry does not compare "system_dirs".
struct SessionDiskHeader
{
    uint32_t version = kSessionDiskVersion;
    std::string libclang_version; // the version text and the stamp of the libclang file
    std::string exe_stamp; // the identity of the hotc executable
    std::string key; // the full session key text
    std::string env; // the include path variables that the libclang driver reads
    // The times of the folders above the system headers: a new toolchain version changes one of them.
    std::string system_dirs;
};

// The bytes of the header and of the data fields of "entry". The caller holds the mutex of "entry".
std::string serialize_entry(const SessionDiskHeader& header, const TranslatorSession::Impl::Entry& entry);
// Reads the data fields into "out". False on a header mismatch or bad bytes; "out" is then reset.
// "got" (not null) receives the header of the file.
bool deserialize_entry(std::string_view bytes, const SessionDiskHeader& expected, TranslatorSession::Impl::Entry& out,
    SessionDiskHeader* got = nullptr);
// The "system_dirs" text of the system headers in "files".
std::string system_dir_stamps(const std::vector<FileStamp>& files);

// The size and the time of the running executable. Empty when the system does not tell it: then no facts cache.
std::string exe_stamp();
// The header of the facts file of "key" for this process.
SessionDiskHeader disk_header(const std::string& key);
// The facts file of "key" in "dir": "<dir>/<hex hash of key>.facts".
std::string facts_file(const std::string& dir, const std::string& key);
// Reads the file into "out". False when the file is missing, does not fit "header" or is bad; "out" is then empty.
bool load_entry_file(const std::string& path, const SessionDiskHeader& header, TranslatorSession::Impl::Entry& out);
// Writes "entry" to the file. When the file holds facts of the same file stamps, they go into "entry" first.
// A failure is no error: a later process parses again. The caller holds the mutex of "entry".
void save_entry_file(const std::string& path, const SessionDiskHeader& header, TranslatorSession::Impl::Entry& entry);

} // namespace hotc::detail
