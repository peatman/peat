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

#ifndef __FILE_IO_H__
#define __FILE_IO_H__

#include <fstream>
#include <map>
#include <string>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "zlib.h"

#include "utils.h"
#define PEAT_FIO_FLAG_READ 1
#define PEAT_FIO_FLAG_LAZY 2
#define PEAT_FIO_FLAG_ICLOSE 4
#define PEAT_FIO_FLAG_WRITE 65536

struct File_Name_And_Ptr_GZ {
    File_Name_And_Ptr_GZ() : ptr(0), was_closed(false) {}
    std::string name;
    gzFile ptr;
#if !defined(_WIN32) || defined(__MINGW32__)
    struct stat sb;
#else
    struct _stat64 sb;
#endif
    PEAT_Bool was_closed;
#ifdef PEAT_OMP
    PEAT_Mutex read_lock;
    PEAT_Mutex write_lock;
    PEAT_Mutex flush_lock; // deferred writing: one flush of this file at a time, so chunks reach it in order
    std::string pending;   // deferred writing: text written but not compressed into the file yet (under write_lock)
    /*
    File_Name_And_Ptr_GZ(const File_Name_And_Ptr_GZ& s) : name(s.name), ptr(s.ptr), was_closed(s.was_closed),sb(s.sb) {}
    File_Name_And_Ptr_GZ& operator=(const File_Name_And_Ptr_GZ& s)  {
        ptr = s.ptr;
        was_closed = s.was_closed;
        sb = s.sb;
        name = s.name;
        return *this;
    }*/
#endif
};

class File_Storage_GZ
{
  public:
    File_Storage_GZ(const std::map<PEAT_Rank, std::string> &files, const int flags, const char *mode_str = NULL, const int v = false);
    File_Storage_GZ(const std::string &file, const int flags, const char *mode_str = NULL, const int v = false);
    void open(const std::map<PEAT_Rank, std::string> &files, const char *mode_str = NULL);
    void open(const PEAT_Rank rank, const char *mode_str = NULL);
    std::string to_string() const; // the list of the files
    void close(const PEAT_Rank rank);
    PEAT_Bool check_open(const PEAT_Rank rank)
    {
        if (fptr.at(rank).ptr)
            return true;
        if (flags & PEAT_FIO_FLAG_LAZY && (!fptr.at(rank).was_closed)) {
            open(rank);
            if (0 == fptr.at(rank).ptr) {
                return false;
            } else {
                return true;
            }
        } else {
            return false;
        }
        return false;
    }
    virtual ~File_Storage_GZ();

    void rewind(const PEAT_Rank rank = PEAT_ANY_RANK)
    {
        if (rank == PEAT_ANY_RANK) {
            for (std::map<PEAT_Rank, File_Name_And_Ptr_GZ>::iterator it = fptr.begin(); it != fptr.end(); ++it) {
                it->second.was_closed = false;
                check_open(it->first);
#ifdef PEAT_OMP
                it->second.write_lock.lock();
#endif
                gzrewind(it->second.ptr);
#ifdef PEAT_OMP
                it->second.write_lock.unlock();
#endif
            }
            bytes_read_total = 0;
        } else {
            fptr.at(rank).was_closed = false;
            if (check_open(rank)) {
                bytes_read_total -= gzoffset(fptr.at(rank).ptr);
#ifdef PEAT_OMP
                fptr.at(rank).write_lock.lock();
#endif
                gzrewind(fptr.at(rank).ptr);
#ifdef PEAT_OMP
                fptr.at(rank).write_lock.unlock();
#endif
            }
        }
    }
    virtual PEAT_Num get_number_of_files() const
    {
        return fptr.size();
    }
    virtual PEAT_Bool is_file_good(const PEAT_Rank rank)
    {
        size_t count = fptr.count(rank);
        if (count == 0) {
            return false;
        }
        const File_Name_And_Ptr_GZ &curFile = fptr.at(rank);
        if (!check_open(rank)) {
            return false;
        }
        return !gzeof(curFile.ptr);
    }
    virtual PEAT_Bool is_any_file_good()
    {
        for (std::map<PEAT_Rank, File_Name_And_Ptr_GZ>::const_iterator it = fptr.begin(); it != fptr.end(); ++it) {
            if (is_file_good(it->first)) {
                return true;
            }
        }
        return false;
    }
    // term ends the line for the parser, the rest of it is a comment (0: no comments)
    virtual PEAT_Bool read_lines(String_Split &lines, const PEAT_Rank rank, const char delim, const char term = ';');
    /* Reads the next trace record: two lines of the file, the function-specific one into func_line and the trace-specific
       one into trace_line. At the end of the file (or if the record is cut) the lines come back empty, like read_lines()
       does; the rank must not be read by several threads at once. */
    PEAT_Bool read_record(String_Split &func_line, String_Split &trace_line, const PEAT_Rank rank, const char delim, const char term = ';');
    virtual void puts(PEAT_Rank rank, const std::string &line)
    {
        if (!(flags & PEAT_FIO_FLAG_WRITE)) {
            throw std::logic_error(peat_format("You couldn't write to file {} opened to read. location: {}:{}", fptr.at(0).name, __FILE__, __LINE__));
        }
        if (fptr.empty())
            return;
        if (rank == PEAT_ANY_RANK)
            rank = fptr.begin()->first;
        if (fptr.count(rank) < 1) {
            fprintf(stderr, "write_line: No file is opened for %d rank. Returning NULL. Program may crash.\n", rank);
            return;
        }
#ifdef PEAT_OMP
        if (deferred) {
            append_pending(rank, line.c_str(), line.size());
            return;
        }
#endif
        if (!check_open(rank)) {
            return;
        }
#ifdef PEAT_OMP
        fptr.at(rank).write_lock.lock();
#endif
        gzputs(fptr.at(rank).ptr, line.c_str());
#ifdef PEAT_OMP
        fptr.at(rank).write_lock.unlock();
#endif
    }
    virtual void puts(PEAT_Rank rank, const char *line)
    {
        if (!(flags & PEAT_FIO_FLAG_WRITE)) {
            throw std::logic_error(peat_format("You couldn't write to file {} opened to read. location: {}:{}", fptr.at(0).name, __FILE__, __LINE__));
        }
        if (fptr.empty())
            return;
        if (rank == PEAT_ANY_RANK)
            rank = fptr.begin()->first;

        if (fptr.count(rank) < 1) {
            fprintf(stderr, "write_line: No file is opened for %d rank. Returning NULL. Program may crash.\n", rank);
            return;
        }
#ifdef PEAT_OMP
        if (deferred) {
            append_pending(rank, line, strlen(line));
            return;
        }
#endif
        if (!check_open(rank)) {
            return;
        }
#ifdef PEAT_OMP
        fptr.at(rank).write_lock.lock();
#endif
        gzputs(fptr.at(rank).ptr, line);
#ifdef PEAT_OMP
        fptr.at(rank).write_lock.unlock();
#endif
    }
#ifdef __GNUC__
    __attribute__((format(printf, 3, 4))) // -Wformat checks the calls
#endif
    virtual void printf(PEAT_Rank rank, const char *format, ...)
    {
        if (!(flags & PEAT_FIO_FLAG_WRITE)) {
            throw std::logic_error(peat_format("You couldn't write to file {} opened to read. location: {}:{}", fptr.at(0).name, __FILE__, __LINE__));
        }
        if (fptr.empty())
            return;
        if (rank == PEAT_ANY_RANK)
            rank = fptr.begin()->first;

        if (fptr.count(rank) < 1) {
            fprintf(stderr, "write_line: No file is opened for %d rank. Returning NULL. Program may crash.\n", rank);
            return;
        }
        va_list argptr;
        va_start(argptr, format);
#ifdef PEAT_OMP
        if (deferred) {
            append_pending_v(rank, format, argptr);
            va_end(argptr);
            return;
        }
#endif
        if (!check_open(rank)) {
            va_end(argptr);
            return;
        }
#ifdef PEAT_OMP
        fptr.at(rank).write_lock.lock();
#endif
        gzvprintf(fptr.at(rank).ptr, format, argptr);
#ifdef PEAT_OMP
        fptr.at(rank).write_lock.unlock();
#endif
        va_end(argptr);
    }
#ifdef PEAT_OMP
    /* Deferred writing (parallel mat): puts()/printf() only append the text to the file's pending buffer, and
       flush_pending() compresses it into the file. Compression is what writing costs, and the thread flushing a file
       pays for it outside whatever lock the writer held. Off by default; set_deferred(false) flushes every file. */
    void set_deferred(PEAT_Bool on)
    {
        if (!on)
            flush_pending();
        deferred = on;
    }
    PEAT_Bool is_deferred() const { return deferred; }
    // compress the pending text of one file if there is at least min_size bytes of it
    void flush_pending(const PEAT_Rank rank, const size_t min_size = 1);
    void flush_pending(); // every file, all of its pending text
#endif

    gzFile get_file_ptr(const PEAT_Rank rank)
    {
        if (fptr.count(rank) < 1) {
            fprintf(stderr, "get_file_ptr:No file is opened for %d rank. Returning NULL. Program may crash.\n", rank);
            return NULL;
        }
        const File_Name_And_Ptr_GZ &curFile = fptr.at(rank);
        check_open(rank);
        return curFile.ptr;
    }
    gzFile get_first_file_ptr()
    {
        if (fptr.empty()) {
            fprintf(stderr, "get_file_ptr:No files are opened. Returning NULL. Program may crash.\n");
            return NULL;
        }
        check_open(fptr.begin()->first);
        const File_Name_And_Ptr_GZ &curFile = fptr.begin()->second;
        return curFile.ptr;
    }
    PEAT_Message_Size get_file_size(int rank) const
    {
        if (!fptr.empty()) {
            if (fptr.count(rank)) {
                return fptr.at(rank).sb.st_size;
            } else {
                return 0;
            }
        }
        return 0;
    }
    PEAT_Message_Size get_all_files_size() const
    {
        PEAT_Message_Size totalBytes = 0;
        if (!fptr.empty()) {
            for (std::map<PEAT_Rank, File_Name_And_Ptr_GZ>::const_iterator it = fptr.begin(); it != fptr.end(); ++it) {
                totalBytes += it->second.sb.st_size;
            }
        }
        return totalBytes;
    }
    PEAT_Message_Size get_bytes_read() const
    {
        return bytes_read_total;
    }
    PEAT_Message_Size get_offest(PEAT_Rank rank)
    {
        check_open(rank);
        return gzoffset(fptr.at(rank).ptr);
    }

  protected:
    // std::map<PEAT_Rank, std::string> get_file_names(const char *dir, const char *tmpl);
    std::map<PEAT_Rank, File_Name_And_Ptr_GZ> fptr;
    int verbose;
    int flags;
    PEAT_Message_Size bytes_read_total;
#ifdef PEAT_OMP
    PEAT_Bool deferred = false;
    void append_pending(const PEAT_Rank rank, const char *text, const size_t len);
    void append_pending_v(const PEAT_Rank rank, const char *format, va_list args);
    void write_pending(File_Name_And_Ptr_GZ &file); // pending text left at close
#endif
};

struct Global_Parameters;
/* The line of the type in <trace_files>.trace.info of the directory, false if there is no such file or line */
PEAT_Bool read_trace_info_line(const std::string &input_path, const std::string &trace_files, PEAT_Record_Type type, String_Split &line);
/* The directory of the .com and .app files of the trace in input_path: input_path itself or, if it has only what mat -f or
   pet wrote, the one trace.info names (PEAT_RT_Paths) */
std::string get_source_path(const Global_Parameters &globals);
/* The times of the trace in the directory are absolute (written by mat -f or pet); false if trace.info does not tell */
PEAT_Bool has_absolute_times(const std::string &input_path, const std::string &trace_files);
/* For the tools that read only the relative times of tractor: ends with an error if the times are absolute */
void check_relative_times(const std::string &input_path, const std::string &trace_files);

#endif // __FILE_IO_H__
