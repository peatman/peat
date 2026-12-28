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
/* Sanity check, off by default (-DPET_CHECK_REFS): a transfer in a TE timeline is counted in the events it names
   as an estimation event is, and pet aborts where an event is destroyed that a transfer or an estimation event still
   names or whose transfer is not over. Without it nothing is counted for the transfers: check_completion() (a transfer
   not over has no finish in its event) and remaining_ee_events keep such events, if they are asked. */
// #define PET_CHECK_REFS
void pet_throw_error(const void *pet_core_ptr, const void *event_ptr, const void *aux_event_ptr, const char *str);
void pet_warning(const void *pet_core_ptr, const void *event_ptr, const char *str); // prints a text once (every time with --verbose)
void pet_print_repeated_warnings();                                              // how often those given more than once came
#endif
