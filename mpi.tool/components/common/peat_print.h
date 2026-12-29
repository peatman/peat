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

#ifndef PEAT_PRINT_H
#define PEAT_PRINT_H
/* peat_format(format, ...) returns a string, peat_print(file, format, ...) writes it with a single call, so lines of several
   threads do not mix. The format is that of std::format: {} for an argument, {:x}, {:8}, {:.6g}, {:10.2f}. */
#include <stdio.h>
#include <string>
#include <utility>
#if __cplusplus >= 202002L || (defined(_MSVC_LANG) && _MSVC_LANG >= 202002L)
#include <version>
#endif

#ifdef __cpp_lib_format
#include <format>

template <typename... Args>
std::string peat_format(std::format_string<Args...> format, Args &&...args)
{
    return std::format(format, std::forward<Args>(args)...);
}

template <typename... Args>
void peat_print(FILE *file, std::format_string<Args...> format, Args &&...args)
{
    fputs(std::format(format, std::forward<Args>(args)...).c_str(), file);
}
#else
/* For C++11 and libraries without std::format (gcc 11 and 12), only what PEAT uses: width, precision and x, f, g for numbers,
   {} alone for strings and characters. A floating point argument needs its type: {:.6g}, {} differs from std::format. */
template <typename T>
std::string peat_format_number(std::string spec, const char *length, char type, T value)
{
    if (!spec.empty() && (spec[spec.size() - 1] == 'x' || spec[spec.size() - 1] == 'f' || spec[spec.size() - 1] == 'g')) {
        type = spec[spec.size() - 1];
        spec.resize(spec.size() - 1);
    }
    spec = "%" + spec + length + type;
    std::string out(static_cast<size_t>(snprintf(NULL, 0, spec.c_str(), value)) + 1, '\0');
    snprintf(&out[0], out.size(), spec.c_str(), value);
    out.resize(out.size() - 1);
    return out;
}
inline std::string peat_format_arg(const std::string &spec, int value) { return peat_format_number(spec, "", 'd', value); }
inline std::string peat_format_arg(const std::string &spec, long value) { return peat_format_number(spec, "l", 'd', value); }
inline std::string peat_format_arg(const std::string &spec, long long value) { return peat_format_number(spec, "ll", 'd', value); }
inline std::string peat_format_arg(const std::string &spec, unsigned value) { return peat_format_number(spec, "", 'u', value); }
inline std::string peat_format_arg(const std::string &spec, unsigned long value) { return peat_format_number(spec, "l", 'u', value); }
inline std::string peat_format_arg(const std::string &spec, unsigned long long value) { return peat_format_number(spec, "ll", 'u', value); }
inline std::string peat_format_arg(const std::string &spec, double value) { return peat_format_number(spec, "", 'g', value); }
inline std::string peat_format_arg(const std::string &, char value) { return std::string(1, value); }
inline std::string peat_format_arg(const std::string &, const char *value) { return value; }
inline std::string peat_format_arg(const std::string &, const std::string &value) { return value; }

/* copies the format up to the next argument, to the end if there is none */
inline const char *peat_format_text(std::string &out, const char *format)
{
    for (; *format && (*format != '{' || format[1] == '{'); ++format) {
        if ((*format == '{' || *format == '}') && format[1] == *format)
            ++format;
        out += *format;
    }
    return format;
}
inline void peat_format_to(std::string &out, const char *format) { peat_format_text(out, format); }
template <typename T, typename... Args>
void peat_format_to(std::string &out, const char *format, const T &value, const Args &...args)
{
    format = peat_format_text(out, format);
    if (!*format)
        return;
    std::string spec;
    for (++format; *format && *format != '}'; ++format)
        if (*format != ':')
            spec += *format;
    out += peat_format_arg(spec, value);
    peat_format_to(out, *format ? format + 1 : format, args...);
}

template <typename... Args>
std::string peat_format(const char *format, const Args &...args)
{
    std::string out;
    peat_format_to(out, format, args...);
    return out;
}

template <typename... Args>
void peat_print(FILE *file, const char *format, const Args &...args)
{
    fputs(peat_format(format, args...).c_str(), file);
}
#endif
#endif
