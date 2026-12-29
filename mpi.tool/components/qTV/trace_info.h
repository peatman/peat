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

#ifndef __TRACE_INFO_H__
#define __TRACE_INFO_H__
#include "../common/common_types.h"
#include "../common/func_id.h"
#include "../common/ptp.h"
#include <QFileInfo>
#include <QString>

class Trace_Info
{
  public:
    Trace_Info();
    bool parse_trace_info_file(QFileInfo &tracefile);
    void update_src_dirs();
    static QString make_absolute_path(const QString &file_path, const QString &relative_dir);

    PEAT_LNum num_colls;
    qreal freq;
    qint32 num_addrs;
    qint32 num_tscs;
    qint32 num_hwcs;
    bool absolute_times; // of the .mpi files: written by mat or pet
    QString path; // of the files of tractor
    QString mpi_path; // of the .mpi files: path, for the output of mat or pet the one of trace.info
    QString trace_files, mpi_files, bind_files, com_ext, app_ext;
    std::vector<PEAT_UID> messages_in_rank;
    std::vector<PEAT_UID> events_in_rank;
    std::vector<PEAT_MPI_Time> mpi_times;
    std::vector<PEAT_Node_Desc> nodes;
    std::map<PEAT_Rank, Times_Sync> rank_times;
    QStringList src_dirs;
    QString trace_info_file;
};

#endif // __TRACE_INFO_H__
