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

#ifndef __PET_DEFINES_H__
#define __PET_DEFINES_H__
/* Records the MPI progress engine runs inside a call on behalf of another, still outstanding nonblocking collective (the
   steps of its schedule) belong to that call: it estimates them as its nested records and its statistics include their
   time. The collective ends with its own records; its completion comes later in its thread anyway.
   Off: such records are matched by communicator and tag to the collective they progress (PET_Core::
   attribute_progress_records), the collective ends no earlier than the last of them and gets their time in statistics. */
#define PET_HOST_OWNS_PROGRESS
void pet_throw_error(const void *pet_core_ptr, const void *event_ptr, const void *aux_event_ptr, const char *str);
void pet_warning(const void *pet_core_ptr, const void *event_ptr, const char *str);
#endif
