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

#include <algorithm>
#include <sstream>
#include <stdexcept>

#include <assert.h>
#include <ctype.h>
#include <filesystem>

#include "utils.h"
// int verbose;

#define LOCOUT   \
    if (verbose) \
    std::cout

String_Split::String_Split(int v) : verbose(v)
{
    buf_size = 2048; // initial size of the buffer mantained
    plain_data_size = 0;
    buf = static_cast<char *>(peat_malloc_aligned(buf_size * sizeof(char), 64));
    tokens_ptr_max_size = 64; // initial number of tokens
    tokens_ptr = static_cast<char **>(peat_malloc_aligned(tokens_ptr_max_size * sizeof(char *), 64));
    ptr_head = 0;
}

String_Split::~String_Split()
{
    peat_free(buf);
    buf = 0;
    buf_size = 0;
    peat_free(tokens_ptr);
    tokens_ptr = 0;
    tokens_ptr_max_size = 0;
    ptr_head = 0;
}

String_Split &String_Split::operator=(const String_Split &from)
{
    if (this != &from) {
        peat_free(buf);
        buf = 0;
        peat_free(tokens_ptr);
        tokens_ptr = 0;
        buf_size = from.buf_size;
        buf = static_cast<char *>(peat_malloc_aligned(buf_size * sizeof(char), 64));
        memcpy(buf, from.buf, buf_size * sizeof(char));
        tokens_ptr_max_size = from.tokens_ptr_max_size;
        ptr_head = from.ptr_head;
        plain_data_size = from.plain_data_size;
        tokens_ptr = static_cast<char **>(peat_malloc_aligned(tokens_ptr_max_size * sizeof(char *), 64));
        char *begline = buf;
        char *endline = buf;
        unsigned long locPtrHead = 0;
        while (locPtrHead < ptr_head) {
            while (*endline != 0x0) {
                ++endline;
            }
            tokens_ptr[locPtrHead] = begline;
            ++endline;
            begline = endline;
            ++locPtrHead;
        }
    } else {
        LOCOUT << "operator= in String_Split tried to copy into itself.\n";
    }
    return *this;
}

std::ostream &operator<<(std::ostream &dbg, const String_Split &data)
{
    dbg << "{";
    for (unsigned long i = 0; i < data.size(); i++) {
        dbg << "{" << data.at(i) << "}";
    }
    dbg << "}";
    return dbg;
}

long String_Split::split(char delimeter, char terminator)
{
    if (!buf) {
        std::ostringstream tmp;
        tmp << "String_Split::split(). No line to split.\n";
        throw std::runtime_error(tmp.str());
    }
    if (ptr_head) {
        std::ostringstream tmp;
        tmp << "String_Split::split(). The line splitted already.\n";
        throw std::runtime_error(tmp.str());
    }
    char *begline = buf;
    char *endline = buf;
    plain_data_size = 0;
    PEAT_Bool endOfLine = (*endline == 0x0);
    while (endOfLine == false) {
        PEAT_Bool stringFound = false;
        while (!(*endline == delimeter || *endline == 0x0 || *endline == getWinEOL() || *endline == get_eventOL() || *endline == terminator)) { // take care about Windows end of line symbols
            ++endline;
            ++plain_data_size;
        }
        if (*endline == getWinEOL() || *endline == get_eventOL() || *endline == terminator) { // set Win EndOFLine to reqular EndOfLine
            *endline = 0x0;
        }
        if (*endline == 0x0) {
            endOfLine = true;
            stringFound = true;
        }
        if (*endline == delimeter) {
            stringFound = true;
        }
        if (stringFound) {
            push_back(begline);
            *endline = 0x0;
        }
        ++endline;
        ++plain_data_size;
        begline = endline;
    }
    return ptr_head;
}

const char *String_Split::at(PEAT_Num id) const
{
    if (id < ptr_head) {
        return tokens_ptr[id];
    } else {
        std::ostringstream tErr;
        tErr << "out of bounds in String_Split::at(" << id << ") in " << __FILE__ << ":" << __LINE__ << " The line is: " << *this << "\n";
        throw std::range_error(tErr.str());
    }
}

char *String_Split::getNewBuffer(long &sizeP)
{
    sizeP = buf_size;
    // for(long i=0; i<buf_size; i++)buf[i]='+';
    // buf[buf_size - 1] = 0x0;
    *buf = 0x0;
    ptr_head = 0; // reset tokenized data
    return buf;
}

char *String_Split::getAdditionBuffer(long &sizeToAdd)
{
    char *addHere = 0;
    char *_buf = static_cast<char *>(peat_malloc_aligned(buf_size * 2 * sizeof(char), 64));
    memcpy(_buf, buf, buf_size);
    peat_free(buf);
    buf = _buf;
    addHere = buf + buf_size - 1; // fgets places 0 at the end of the string
    sizeToAdd = buf_size + 1;
    buf_size = buf_size * 2;
    // buf[buf_size - 1] = 0x0;
    return addHere;
}

void String_Split::push_back(char *elem)
{
    if (!(ptr_head < tokens_ptr_max_size)) {
        char **_ptr = static_cast<char **>(peat_malloc_aligned(tokens_ptr_max_size * 2 * sizeof(char *), 64)); // double the pointers storage
        memcpy(_ptr, tokens_ptr, tokens_ptr_max_size * sizeof(char *));
        peat_free(tokens_ptr);
        tokens_ptr = _ptr;
        tokens_ptr_max_size = tokens_ptr_max_size * 2;
    }
    tokens_ptr[ptr_head] = elem;
    ptr_head++;
}

void splt_slow(const std::string &str, std::vector<std::string> &v, const char delim) // TODO should be deleted
{
    // doesn't care of Windows end of line symbol
    v.clear();
    if (str.empty()) {
        return;
    }
    std::string::size_type begLine = 0;
    std::string::size_type endLine = 0;
    std::string dstr(1, delim);
    // const char winEndOfLine=13;
    do {
        endLine = str.find(dstr, begLine);
        std::string newLex(str, begLine, endLine - begLine);
        v.push_back(newLex);
        begLine = endLine + 1;
    } while (endLine != std::string::npos);
}

/* name is <prefix><rank>[.out][.gz], prefix is <trace files><extension>. : copies and backups beside the trace are not taken for it */
static PEAT_Bool parse_rank_file_name(const std::string &name, const std::string &prefix, PEAT_Rank &rank)
{
    if (name.compare(0, prefix.size(), prefix) != 0)
        return false;
    const std::size_t rank_end = std::min(name.find_first_not_of("0123456789", prefix.size()), name.size());
    if (rank_end == prefix.size())
        return false;
    const std::string rest = name.substr(rank_end);
    if (!rest.empty() && rest != ".gz" && rest != ".out" && rest != ".out.gz")
        return false;
    extract(rank, name.substr(prefix.size(), rank_end - prefix.size()).c_str());
    return true;
}

std::map<PEAT_Rank, std::string> get_file_names(const std::string &dir, const std::string &beginName, const std::string &fileExtension, PEAT_Bool throw_exeptions)
{
    return get_file_names(dir, beginName, fileExtension, std::set<PEAT_Rank>(), throw_exeptions);
}

/* the files of the ranks of rank_set, of all ranks if it is empty */
std::map<PEAT_Rank, std::string> get_file_names(const std::string &dir, const std::string &beginName, const std::string &fileExtension, const std::set<PEAT_Rank> &rank_set, PEAT_Bool throw_exeptions)
{
    const std::string prefix = beginName + fileExtension + ".";
    std::map<PEAT_Rank, std::string> names;
    const auto add_name = [&](const std::string &name) {
        PEAT_Rank rank = 0;
        if (!parse_rank_file_name(name, prefix, rank) || (!rank_set.empty() && !rank_set.count(rank)))
            return;
        const auto known = names.emplace(rank, name);
        if (!known.second && name < known.first->second) // the trace itself goes before the .out made of it
            known.first->second = name;
    };
    for (const std::filesystem::directory_entry &entry : std::filesystem::directory_iterator(dir))
        add_name(entry.path().filename().string());
    if (names.empty() && throw_exeptions) {
        std::ostringstream tmp;
        tmp << "No files " << prefix << "<rank>[.gz] found in " << dir << "\n";
        throw std::runtime_error(tmp.str());
    }
    for (std::map<PEAT_Rank, std::string>::iterator it = names.begin(); it != names.end(); ++it)
        it->second = std::filesystem::canonical(std::filesystem::path(dir) / it->second).string();
    return names;
}

void peat_mkdir(const std::string &path)
{
    std::error_code error;
    std::filesystem::create_directories(path, error);
    if (error)
        std::cerr << "Can't create the directory " << path << ": " << error.message() << std::endl;
}

#include <time.h>
double Wtime(void)
{
    double t_clock = clock();
    t_clock /= CLOCKS_PER_SEC;
    return t_clock;
}

char *peat_strupr(char *str)
{
    for (char *p = str; *p; ++p)
        *p = static_cast<char>(toupper(static_cast<unsigned char>(*p)));
    return str;
}

/* the path from the directory from to the directory to, to itself if there is none (another drive of Windows) */
std::string peat_get_relative_path(const std::string &from, const std::string &to)
{
    return std::filesystem::proximate(to, from).string();
}
