#pragma once
#ifndef SCANDATA_H
#define SCANDATA_H

// Reading saved measurements back: .mca spectra, grouping a folder into
// scans (one scan = the ktk_NN_... files of one measurement), and the scan
// description the measurement worker writes (measurement_<time>.json).
// Independent of wx, so it can be tested on its own.

#include <filesystem>
#include <string>
#include <vector>

namespace ScanData
{
	struct Spectrum
	{
		std::vector<unsigned long> counts{};
		double binKeV{ 0.0 };
		double liveTimeS{ 0.0 };   // 0 if the file has none ("n/a" or old files)
		double realTimeS{ 0.0 };
		std::filesystem::path file{};

		int pointNumber{ 0 };      // NN in ktk_NN_...
		double position{ 0.0 };    // first-axis position from the file name
		double exposureS{ 0.0 };   // from the file name

		auto CountsBetween(double fromKeV, double toKeV) const -> unsigned long long;
		// Counts in the band minus a linear background under it, estimated
		// from `edgeChannels` channels just outside each side. Can be < 0
		// for a band without a peak.
		auto NetCountsBetween(double fromKeV, double toKeV, int edgeChannels = 6) const -> double;
		auto MaxEnergyKeV() const -> double { return counts.empty() ? 0.0 : (counts.size() - 1) * binKeV; }
		// Seconds to normalise by: live time if known, else exposure, else 1.
		auto NormalisationSeconds() const -> double;
	};

	struct Scan
	{
		std::string key{};         // e.g. "2026-12-02_14H_30M_00S" (shared by the scan's files)
		std::filesystem::path folder{};
		std::vector<Spectrum> points{}; // sorted by point number

		// From measurement_<key>.json when present
		bool hasDescription{ false };
		int axisNumber{ -1 };
		std::string axisName{};
		double exposureS{ 0.0 };
		int plannedPoints{ 0 };
	};

	struct ScanInfo
	{
		std::string key{};
		int pointCount{ 0 };
		std::filesystem::file_time_type newest{};
	};

	// Reads one .mca file as written by VEXOTControl/ProSpect.
	auto ReadMcaFile(const std::filesystem::path& path, Spectrum& spectrum, std::string* error = nullptr) -> bool;

	// Parses ktk_NN_<key>_<exposure>s_1A_<pos>_2A_<pos>.mca. Returns false
	// for other names.
	auto ParseScanFileName(const std::string& fileName, std::string& key, int& pointNumber, double& exposureS, double& position) -> bool;

	// Scans found in a folder, newest first.
	auto FindScans(const std::filesystem::path& folder) -> std::vector<ScanInfo>;

	// Loads (or, if `scan` already holds some points of this scan, extends)
	// a scan. Returns the number of newly loaded points; files that can't
	// be read are skipped and described in `warnings`.
	auto LoadScan(const std::filesystem::path& folder, const std::string& key, Scan& scan, std::string* warnings = nullptr) -> int;

	// Human-readable label for a scan key ("2026-12-02 14:30:00").
	auto DescribeKey(const std::string& key) -> std::string;
}

#endif // !SCANDATA_H
