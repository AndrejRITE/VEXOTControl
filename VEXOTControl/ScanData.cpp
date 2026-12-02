#include "ScanData.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>

#include <nlohmann/json.hpp>

namespace ScanData
{
	namespace
	{
		auto Trim(std::string text) -> std::string
		{
			const auto first = text.find_first_not_of(" \t\r\n");
			if (first == std::string::npos)
				return {};
			const auto last = text.find_last_not_of(" \t\r\n");
			return text.substr(first, last - first + 1);
		}

		// "9,345 s" / "0,003750" / "2,4866 kcps" -> number; false for "n/a"
		auto ParseDecimal(const std::string& text, double& value) -> bool
		{
			std::string number{};
			for (const char ch : text)
			{
				if ((ch >= '0' && ch <= '9') || ch == '-' || ch == '+')
					number += ch;
				else if (ch == ',' || ch == '.')
					number += '.';
				else if (!number.empty())
					break;
			}

			if (number.empty())
				return false;

			try
			{
				value = std::stod(number);
				return std::isfinite(value);
			}
			catch (...)
			{
				return false;
			}
		}

		auto PathToUtf8(const std::filesystem::path& path) -> std::string
		{
			const auto utf8 = path.u8string();
			return std::string(utf8.begin(), utf8.end());
		}
	}

	auto Spectrum::CountsBetween(double fromKeV, double toKeV) const -> unsigned long long
	{
		if (counts.empty() || binKeV <= 0.0)
			return 0;

		if (fromKeV > toKeV)
			std::swap(fromKeV, toKeV);

		const long long last = static_cast<long long>(counts.size()) - 1;
		const long long first = std::clamp(static_cast<long long>(std::ceil(fromKeV / binKeV - 1e-9)), 0LL, last);
		const long long end = std::clamp(static_cast<long long>(std::floor(toKeV / binKeV + 1e-9)), 0LL, last);

		unsigned long long sum = 0;
		for (long long i = first; i <= end; ++i)
			sum += counts[static_cast<std::size_t>(i)];
		return sum;
	}

	auto Spectrum::NetCountsBetween(double fromKeV, double toKeV, int edgeChannels) const -> double
	{
		if (counts.empty() || binKeV <= 0.0)
			return 0.0;

		if (fromKeV > toKeV)
			std::swap(fromKeV, toKeV);

		const long long last = static_cast<long long>(counts.size()) - 1;
		const long long first = std::clamp(static_cast<long long>(std::ceil(fromKeV / binKeV - 1e-9)), 0LL, last);
		const long long end = std::clamp(static_cast<long long>(std::floor(toKeV / binKeV + 1e-9)), 0LL, last);
		if (end < first)
			return 0.0;

		const auto meanOf = [&](long long from, long long to)
			{
				from = std::clamp(from, 0LL, last);
				to = std::clamp(to, 0LL, last);
				if (to < from)
					return 0.0;
				double sum = 0.0;
				for (long long i = from; i <= to; ++i)
					sum += static_cast<double>(counts[static_cast<std::size_t>(i)]);
				return sum / static_cast<double>(to - from + 1);
			};

		const double left = meanOf(first - edgeChannels, first - 1);
		const double right = meanOf(end + 1, end + edgeChannels);

		double gross = 0.0;
		for (long long i = first; i <= end; ++i)
			gross += static_cast<double>(counts[static_cast<std::size_t>(i)]);

		return gross - static_cast<double>(end - first + 1) * (left + right) / 2.0;
	}

	auto Spectrum::NormalisationSeconds() const -> double
	{
		if (liveTimeS > 0.0)
			return liveTimeS;
		if (exposureS > 0.0)
			return exposureS;
		return 1.0;
	}

	auto ReadMcaFile(const std::filesystem::path& path, Spectrum& spectrum, std::string* error) -> bool
	{
		const auto fail = [&](const std::string& message)
			{
				if (error)
					*error = PathToUtf8(path.filename()) + ": " + message;
				return false;
			};

		std::ifstream in(path);
		if (!in)
			return fail("can't be opened");

		spectrum = Spectrum{};
		spectrum.file = path;

		// Header: "Name = value" lines, then a blank line, then the channel
		// count on its own line, then one count per line.
		std::string line{};
		long long declaredChannels = -1;
		bool inHeader = true;

		while (std::getline(in, line))
		{
			const std::string trimmed = Trim(line);

			if (inHeader)
			{
				const auto equals = trimmed.find('=');
				if (equals != std::string::npos)
				{
					const std::string name = Trim(trimmed.substr(0, equals));
					const std::string value = Trim(trimmed.substr(equals + 1));
					double number{};

					if (name == "Bin Size" && ParseDecimal(value, number))
						spectrum.binKeV = number;
					else if (name == "Live Time:" && ParseDecimal(value, number))
						spectrum.liveTimeS = number;
					else if (name == "Real Time:" && ParseDecimal(value, number))
						spectrum.realTimeS = number;
					continue;
				}

				if (trimmed.empty())
					continue;

				// First bare number after the header: the channel count
				double number{};
				if (ParseDecimal(trimmed, number))
				{
					declaredChannels = static_cast<long long>(number);
					inHeader = false;
				}
				continue;
			}

			if (trimmed.empty())
				continue;

			try
			{
				spectrum.counts.push_back(static_cast<unsigned long>(std::stoull(trimmed)));
			}
			catch (...)
			{
				return fail("unreadable count \"" + trimmed + "\"");
			}
		}

		if (spectrum.counts.empty())
			return fail("no spectrum data");

		if (declaredChannels > 0 && static_cast<long long>(spectrum.counts.size()) < declaredChannels)
			return fail("spectrum is shorter than its header says (file incomplete?)");

		if (spectrum.binKeV <= 0.0)
			return fail("no bin size in the header");

		return true;
	}

	auto ParseScanFileName(const std::string& fileName, std::string& key, int& pointNumber, double& exposureS, double& position) -> bool
	{
		// ktk_07_2026-12-02_14H_30M_00S_10s_1A_-0_350_2A_0_000.mca (current)
		// ktk_07_11H_48M_53S_1s_1A_0_000_2A_0_000.mca              (before dates)
		static const std::regex pattern
		(
			R"(^ktk_(\d+)_(.+)_(\d+)s_1A_(-?)(\d+)_(\d+)_2A_-?\d+_\d+\.mca$)",
			std::regex::icase
		);

		std::smatch match{};
		if (!std::regex_match(fileName, match, pattern))
			return false;

		pointNumber = std::stoi(match[1].str());
		key = match[2].str();
		exposureS = std::stod(match[3].str());

		const double magnitude = std::stod(match[5].str() + "." + match[6].str());
		position = match[4].str() == "-" ? -magnitude : magnitude;
		return true;
	}

	auto FindScans(const std::filesystem::path& folder) -> std::vector<ScanInfo>
	{
		std::map<std::string, ScanInfo> scans{};

		std::error_code ec{};
		for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
		{
			std::error_code fileEc{};
			if (!it->is_regular_file(fileEc))
				continue;

			const std::string name = PathToUtf8(it->path().filename());
			std::string key{};
			int number{};
			double exposure{}, position{};
			if (!ParseScanFileName(name, key, number, exposure, position))
				continue;

			auto& info = scans[key];
			info.key = key;
			++info.pointCount;

			const auto written = it->last_write_time(fileEc);
			if (!fileEc && written > info.newest)
				info.newest = written;
		}

		std::vector<ScanInfo> result{};
		for (auto& [key, info] : scans)
			result.push_back(info);

		std::sort(result.begin(), result.end(), [](const ScanInfo& a, const ScanInfo& b) { return a.newest > b.newest; });
		return result;
	}

	auto LoadScan(const std::filesystem::path& folder, const std::string& key, Scan& scan, std::string* warnings) -> int
	{
		if (scan.key != key || scan.folder != folder)
		{
			scan = Scan{};
			scan.key = key;
			scan.folder = folder;
		}

		// Scan description written by the measurement worker
		if (!scan.hasDescription)
		{
			const std::string metaName = "measurement_" + key + ".json";
			const auto metaPath = folder / std::filesystem::path(std::u8string(metaName.begin(), metaName.end()));
			std::ifstream in(metaPath);
			if (in)
			{
				try
				{
					nlohmann::json meta;
					in >> meta;
					if (meta.contains("axis") && meta["axis"].is_object())
					{
						scan.axisNumber = meta["axis"].value("number", -1);
						scan.axisName = meta["axis"].value("name", std::string{});
					}
					scan.exposureS = meta.value("exposure_s", 0.0);
					scan.plannedPoints = meta.value("points", 0);
					scan.hasDescription = true;
				}
				catch (...)
				{
					if (warnings)
						*warnings += "measurement_" + key + ".json can't be read; the scan axis is unknown.\n";
				}
			}
		}

		std::set<std::filesystem::path> known{};
		for (const auto& point : scan.points)
			known.insert(point.file.filename());

		int added = 0;
		std::error_code ec{};
		for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
		{
			std::error_code fileEc{};
			if (!it->is_regular_file(fileEc) || known.count(it->path().filename()))
				continue;

			std::string fileKey{};
			int number{};
			double exposure{}, position{};
			if (!ParseScanFileName(PathToUtf8(it->path().filename()), fileKey, number, exposure, position) || fileKey != key)
				continue;

			Spectrum spectrum{};
			std::string error{};
			if (!ReadMcaFile(it->path(), spectrum, &error))
			{
				// A file still being written during a measurement is picked up
				// on the next refresh; others are reported.
				if (warnings)
					*warnings += error + "\n";
				continue;
			}

			spectrum.pointNumber = number;
			spectrum.exposureS = exposure;
			spectrum.position = position;
			scan.points.push_back(std::move(spectrum));
			++added;
		}

		std::sort(scan.points.begin(), scan.points.end(), [](const Spectrum& a, const Spectrum& b) { return a.pointNumber < b.pointNumber; });

		if (scan.exposureS <= 0.0 && !scan.points.empty())
			scan.exposureS = scan.points.front().exposureS;

		return added;
	}

	auto DescribeKey(const std::string& key) -> std::string
	{
		// "2026-12-02_14H_30M_00S" -> "2026-12-02 14:30:00"; "11H_48M_53S" -> "11:48:53"
		static const std::regex withDate(R"(^(\d{4}-\d{2}-\d{2})_(\d{2})H_(\d{2})M_(\d{2})S$)");
		static const std::regex timeOnly(R"(^(\d{2})H_(\d{2})M_(\d{2})S$)");

		std::smatch match{};
		if (std::regex_match(key, match, withDate))
			return match[1].str() + " " + match[2].str() + ":" + match[3].str() + ":" + match[4].str();
		if (std::regex_match(key, match, timeOnly))
			return match[1].str() + ":" + match[2].str() + ":" + match[3].str();
		return key;
	}
}
