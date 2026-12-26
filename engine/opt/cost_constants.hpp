#pragma once

/// Nanoseconds. Written by bench/calibrate.py, which explains how they are measured.
namespace quarry::opt::constants {

inline constexpr double stored_number = 2.81;   // reading a value from a file
inline constexpr double stored_text = 25.24;    // the same for a text
inline constexpr double operation = 1.35;       // one operator for one row
inline constexpr double text_operation = 25.01; // one that has a text on one of its sides
inline constexpr double copy_number = 0.78;     // one value of a row that a step keeps or gives
inline constexpr double copy_text = 21.16;      // the same for a text
inline constexpr double build_row = 113.31;     // one row of the right side of a join
inline constexpr double probe_row = 6.93;       // one row of the left side
inline constexpr double key = 1.90;             // one key of a row on either side
inline constexpr double cache = 0.70;           // for each doubling of the right side above `cached_rows`
inline constexpr double pair = 8.26;            // two rows with the same keys
inline constexpr double group_row = 1.63;       // one row of an aggregation
inline constexpr double group = 144.25;         // one group
inline constexpr double call = 5.19;            // one aggregate function for one row
inline constexpr double compare = 6.75;         // two rows of a sort

/// A hash table with fewer rows is as fast as a tiny one.
inline constexpr double cached_rows = 4096;

} // namespace quarry::opt::constants
