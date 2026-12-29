/*
 * This file is part of PEAT (Performance Estimation & Analysing Toolkit).
 * Copyright (C) 2026 by Alex Knyazev
 *
 * PEAT is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * PEAT is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with PEAT.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <cassert>
#include <filesystem>
#include <map>
#include <stdexcept>
#include <string>
#if !defined(_WIN32) || defined(__MINGW32__)
#include <unistd.h>
#endif
#include <vector>

#include "common_types.h"
#include "file_io.h"

#if defined(_WIN32) && !defined(__MINGW32__)
#define stat(x, y) _stat64(x, y)
#endif

void File_Storage_GZ::open(const PEAT_Rank rank, const char *mode_str)
{
#ifdef PEAT_OMP
    fptr.at(rank).read_lock.lock();
#endif
    std::string mode;
    if (flags & PEAT_FIO_FLAG_READ) {
        if (mode_str)
            mode = mode_str;
        else
            mode = "r";
    } else if (flags & PEAT_FIO_FLAG_WRITE) {
        if (mode_str)
            mode = mode_str;
        else
            mode = "wT";
    } else {
        throw std::logic_error("Unknow file mode in FileStorage ctor.");
    }
    fptr.at(rank).ptr = gzopen(fptr.at(rank).name.c_str(), mode.c_str());
    if (fptr.at(rank).ptr) {
        if (verbose)
            peat_print(stdout, "File {} successfully opened.\n", fptr.at(rank).name);
    } else {
        if (verbose)
            peat_print(stderr, "Can't open file {} error {}\n", fptr.at(rank).name, strerror(errno));
        // throw std::runtime_error(errTxt.str());
    }
#ifdef PEAT_OMP
    fptr.at(rank).read_lock.unlock();
#endif
}
void File_Storage_GZ::close(const PEAT_Rank rank)
{
    if (fptr.count(rank) == 1) {
        if (fptr.at(rank).ptr) {
#ifdef PEAT_OMP
            write_pending(fptr.at(rank));
#endif
            gzclose(fptr.at(rank).ptr);
            fptr.at(rank).ptr = NULL;
        } else {
            if (verbose)
                peat_print(stderr, "File {} is already closed{}\n", fptr.at(rank).name, strerror(errno));
            // throw std::runtime_error(errTxt.str());
        }
    }
}

void File_Storage_GZ::open(const std::map<PEAT_Rank, std::string> &files, const char *mode_str)
{
    std::string mode;
    if (flags & PEAT_FIO_FLAG_READ) {
        if (mode_str)
            mode = mode_str;
        else
            mode = "r";
    } else if (flags & PEAT_FIO_FLAG_WRITE) {
        if (mode_str)
            mode = mode_str;
        else
            mode = "wT";
    } else {
        throw std::logic_error("Unknow file mode in FileStorage ctor.");
    }

    for (std::map<PEAT_Rank, std::string>::const_iterator it = files.begin(); it != files.end(); ++it) {
        std::pair<std::map<PEAT_Rank, File_Name_And_Ptr_GZ>::iterator, PEAT_Bool> ret;
        const std::string &currentfile_name = it->second;

        File_Name_And_Ptr_GZ fnameptr;
        fnameptr.name = currentfile_name;
        if (flags & PEAT_FIO_FLAG_READ) { // no need to check file if writing
            if (stat(fnameptr.name.c_str(), &fnameptr.sb)) {
                // int this_errno = errno;
                fnameptr.name += ".gz";
                stat(fnameptr.name.c_str(), &fnameptr.sb);
            }
        }
#ifdef PEAT_OMP
        fnameptr.read_lock.lock();
#endif
        if (!(flags & PEAT_FIO_FLAG_LAZY)) {
            fnameptr.ptr = gzopen(fnameptr.name.c_str(), mode.c_str());
            if (fnameptr.ptr) {
                if (verbose)
                    peat_print(stdout, "File {} successfully opened.\n", fnameptr.name);
            } else {
                if (verbose)
                    peat_print(stderr, "Can't open file {} error {}\n", fnameptr.name, strerror(errno));
                // throw std::runtime_error(errTxt.str());
            }
        }
        ret = fptr.insert(std::pair<PEAT_Rank, File_Name_And_Ptr_GZ>(it->first, fnameptr));
        if (!ret.second) {
            if (verbose)
                peat_print(stderr, "Can't store pointer to file {}\n", fnameptr.name);
        }
#ifdef PEAT_OMP
        fnameptr.read_lock.unlock();
#endif
    }
    return;
}

File_Storage_GZ::File_Storage_GZ(const std::map<PEAT_Rank, std::string> &files, const int iflags, const char *mode_str, const int v) : verbose(v), flags(iflags), bytes_read_total(0)
{
    open(files, mode_str);
}

File_Storage_GZ::File_Storage_GZ(const std::string &file, const int iflags, const char *mode_str, const int v) : verbose(v), flags(iflags), bytes_read_total(0)
{
    std::map<PEAT_Rank, std::string> file_stub;
    file_stub[0] = file;
    open(file_stub, mode_str);
}

File_Storage_GZ::~File_Storage_GZ()
{
    if (!fptr.empty()) {
        for (std::map<PEAT_Rank, File_Name_And_Ptr_GZ>::iterator it = fptr.begin(); it != fptr.end(); ++it) {
            if (verbose)
                peat_print(stdout, "File {} successfully closed.\n", it->second.name);
#ifdef PEAT_OMP
            if (it->second.ptr)
                write_pending(it->second);
            it->second.read_lock.lock();
#endif
            if (it->second.ptr)
                gzclose(it->second.ptr);
            it->second.ptr = 0;
#ifdef PEAT_OMP
            it->second.read_lock.unlock();
#endif
        }
        fptr.clear();
    }
}

#ifdef PEAT_OMP
void File_Storage_GZ::append_pending(const PEAT_Rank rank, const char *text, const size_t len)
{
    File_Name_And_Ptr_GZ &file = fptr.at(rank);
    file.write_lock.lock();
    file.pending.append(text, len);
    file.write_lock.unlock();
}
void File_Storage_GZ::append_pending_v(const PEAT_Rank rank, const char *format, va_list args)
{
    char small[512];
    va_list again;
    va_copy(again, args);
    const int len = vsnprintf(small, sizeof(small), format, args);
    if (len < 0) {
        va_end(again);
        return;
    }
    File_Name_And_Ptr_GZ &file = fptr.at(rank);
    file.write_lock.lock();
    if (static_cast<size_t>(len) < sizeof(small)) {
        file.pending.append(small, static_cast<size_t>(len));
    } else {
        const size_t at = file.pending.size();
        file.pending.resize(at + static_cast<size_t>(len) + 1);
        vsnprintf(&file.pending[at], static_cast<size_t>(len) + 1, format, again);
        file.pending.resize(at + static_cast<size_t>(len));
    }
    file.write_lock.unlock();
    va_end(again);
}
void File_Storage_GZ::flush_pending(const PEAT_Rank rank, const size_t min_size)
{
    std::map<PEAT_Rank, File_Name_And_Ptr_GZ>::iterator it = fptr.find(rank);
    if (it == fptr.end())
        return;
    File_Name_And_Ptr_GZ &file = it->second;
    std::string out;
    file.flush_lock.lock(); // taken before the text: a later chunk can't overtake this one into the file
    file.write_lock.lock();
    if (file.pending.size() >= min_size && !file.pending.empty())
        out.swap(file.pending);
    file.write_lock.unlock();
    if (!out.empty() && check_open(rank))
        gzwrite(file.ptr, out.data(), static_cast<unsigned>(out.size()));
    file.flush_lock.unlock();
}
void File_Storage_GZ::flush_pending()
{
    for (std::map<PEAT_Rank, File_Name_And_Ptr_GZ>::iterator it = fptr.begin(); it != fptr.end(); ++it)
        flush_pending(it->first);
}
void File_Storage_GZ::write_pending(File_Name_And_Ptr_GZ &file)
{
    if (!file.pending.empty() && file.ptr)
        gzwrite(file.ptr, file.pending.data(), static_cast<unsigned>(file.pending.size()));
    file.pending.clear();
}
#endif

PEAT_Bool File_Storage_GZ::read_lines(String_Split &lines, const PEAT_Rank rank, const char delim, const char term)
{
    PEAT_Message_Size localBytesRead = 0, beforeReadOffset = 0, afterReadOffset = 0;
    if (fptr.empty()) {
        return false;
    }
    if (!is_file_good(rank)) {
        return false;
    }
    if (!fptr.count(rank)) {
        throw std::runtime_error(peat_format("Can't access to the file at rank {}\n", rank));
    }
    File_Name_And_Ptr_GZ &file = fptr.at(rank);
    assert(file.ptr);
#ifdef PEAT_OMP
    file.read_lock.lock();
#endif

    long maxLineInDatFile = 0;
    char *ptrBuf = lines.getNewBuffer(maxLineInDatFile);
    ptrBuf[maxLineInDatFile - 2] = 0x0; // indicator of the buffer is not enougth (instead strnlen() usage)
    beforeReadOffset = gzoffset(file.ptr);
    gzgets(file.ptr, ptrBuf, maxLineInDatFile);
    afterReadOffset = gzoffset(file.ptr);
    localBytesRead += llabs(afterReadOffset - beforeReadOffset);
    if (gzeof(file.ptr)) {
        if (verbose)
            peat_print(stdout, "End of {} reached\n", file.name);
        if (flags & PEAT_FIO_FLAG_ICLOSE) {
            if (file.ptr)
                gzclose(file.ptr);
            file.ptr = 0;
            file.was_closed = true;
            if (verbose)
                peat_print(stdout, "{} was closed\n", file.name);
        }
    } else {
        while (0x0 != ptrBuf[maxLineInDatFile - 2] && String_Split::get_eventOL() != ptrBuf[maxLineInDatFile - 2] && String_Split::getWinEOL() != ptrBuf[maxLineInDatFile - 2]) { // gzgets put \0 byte at the end
            ptrBuf = lines.getAdditionBuffer(maxLineInDatFile);
            ptrBuf[maxLineInDatFile - 2] = 0x0;
            beforeReadOffset = gzoffset(file.ptr);
            gzgets(file.ptr, ptrBuf, maxLineInDatFile); // file.ptr->get_event(tladd, maxLineInDatFile);
            afterReadOffset = gzoffset(file.ptr);
            localBytesRead += llabs(afterReadOffset - beforeReadOffset); // localBytesRead += file.ptr->gcount();
        }
    }

    lines.split(delim, term);
    // cerr << "DEBUG " << lines << "\n";
    if (lines.empty()) {
        if (verbose)
            peat_print(stderr, "No delimeted lines found in {} while reading {}\n", lines.data(), file.name);
    }
    // P2PCERR << "FileStorage::read_lines " << lines << endl;
#ifdef PEAT_OMP
#pragma omp atomic
#endif
    bytes_read_total += localBytesRead;
#ifdef PEAT_OMP
    file.read_lock.unlock();
#endif
    return true;
}

PEAT_Bool File_Storage_GZ::read_record(String_Split &func_line, String_Split &trace_line, const PEAT_Rank rank, const char delim, const char term)
{
    trace_line.clear();
    if (!read_lines(func_line, rank, delim, term)) {
        return false;
    }
    if (func_line.empty()) { // end of the file: nothing to pair
        return true;
    }
    return read_lines(trace_line, rank, delim, term);
}

std::string File_Storage_GZ::to_string() const
{
    std::string out = "Rank\tName\tSize(bytes)\n";
    for (std::map<PEAT_Rank, File_Name_And_Ptr_GZ>::const_iterator it = fptr.begin(); it != fptr.end(); ++it)
        out += peat_format("{}\t{}\t{}\n", it->first, it->second.name, (long long)it->second.sb.st_size);
    return out + peat_format("Total {} files in storage.\n", fptr.size());
}

PEAT_Bool read_trace_info_line(const std::string &input_path, const std::string &trace_files, PEAT_Record_Type type, String_Split &line)
{
    const std::string name = input_path + DIR_DELIMITER + trace_files + ".trace.info";
    if (!std::filesystem::exists(name))
        return false;
    File_Storage_GZ info(name, PEAT_FIO_FLAG_READ | PEAT_FIO_FLAG_LAZY | PEAT_FIO_FLAG_ICLOSE, NULL, false);
    while (info.read_lines(line, 0, '|')) {
        PEAT_Record_Type line_type = PEAT_RT_Remark;
        if (line.size() > 1)
            extract(line_type, line.at(0));
        if (line_type == type)
            return true;
    }
    return false;
}

std::string get_source_path(const Global_Parameters &globals)
{
    const std::string app_name = DIR_DELIMITER + globals.trace_files + globals.app_ext;
    String_Split line;
    if (std::filesystem::exists(globals.input_path + app_name) || std::filesystem::exists(globals.input_path + app_name + ".gz") ||
        !read_trace_info_line(globals.input_path, globals.trace_files, PEAT_RT_Paths, line))
        return globals.input_path;
    return (std::filesystem::path(globals.input_path) / line.at(1)).lexically_normal().string(); // an absolute one replaces input_path
}

PEAT_Bool has_absolute_times(const std::string &input_path, const std::string &trace_files)
{
    String_Split line;
    int absolute = 0;
    if (read_trace_info_line(input_path, trace_files, PEAT_RT_Trace_Times, line))
        extract(absolute, line.at(1));
    return absolute != 0;
}

void check_relative_times(const std::string &input_path, const std::string &trace_files)
{
    if (has_absolute_times(input_path, trace_files))
        peat_throw_error(("The trace in " + input_path + " is an output of mat -f or pet (absolute times, see trace.info), a trace of tractor is needed.\n").c_str());
}
