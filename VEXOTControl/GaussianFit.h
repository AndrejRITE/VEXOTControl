#pragma once
#ifndef GAUSSIANFIT_H
#define GAUSSIANFIT_H

// Weighted least-squares fit of  y = baseline + amplitude * exp(-(x - centre)^2 / (2 sigma^2))
// by Levenberg-Marquardt. Used to find the best stage position from a
// scan profile (an element's count rate versus position).

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

namespace GaussianFit
{
	struct Result
	{
		bool ok{ false };
		std::string message{};   // why it failed, or a caveat
		double centre{}, sigma{}, amplitude{}, baseline{};
		double fwhm{};           // 2.3548 sigma
		double centreError{};    // 1 standard error from the covariance
		double rSquared{};
		bool centreInsideScan{ false };

		auto Evaluate(double x) const -> double
		{
			const double z = (x - centre) / sigma;
			return baseline + amplitude * std::exp(-0.5 * z * z);
		}
	};

	namespace Detail
	{
		// Solves A x = b for a 4x4 system (Gaussian elimination, partial pivoting).
		inline auto Solve4(std::array<std::array<double, 4>, 4> a, std::array<double, 4> b, std::array<double, 4>& x) -> bool
		{
			for (int col = 0; col < 4; ++col)
			{
				int pivot = col;
				for (int r = col + 1; r < 4; ++r)
					if (std::abs(a[r][col]) > std::abs(a[pivot][col]))
						pivot = r;

				if (std::abs(a[pivot][col]) < 1e-300)
					return false;

				std::swap(a[col], a[pivot]);
				std::swap(b[col], b[pivot]);

				for (int r = col + 1; r < 4; ++r)
				{
					const double f = a[r][col] / a[col][col];
					for (int c = col; c < 4; ++c)
						a[r][c] -= f * a[col][c];
					b[r] -= f * b[col];
				}
			}

			for (int r = 3; r >= 0; --r)
			{
				double sum = b[r];
				for (int c = r + 1; c < 4; ++c)
					sum -= a[r][c] * x[c];
				x[r] = sum / a[r][r];
			}

			return std::all_of(x.begin(), x.end(), [](double v) { return std::isfinite(v); });
		}
	}

	// x: positions, y: values, sigmaY: 1-sigma uncertainty of each y (> 0;
	// pass an empty vector for equal weights).
	inline auto Fit(const std::vector<double>& x, const std::vector<double>& y, const std::vector<double>& sigmaY) -> Result
	{
		Result result{};
		const std::size_t n = x.size();

		if (n != y.size() || (!sigmaY.empty() && sigmaY.size() != n))
		{
			result.message = "internal error: data sizes differ";
			return result;
		}

		if (n < 5)
		{
			result.message = "at least 5 points are needed for a fit";
			return result;
		}

		std::vector<double> w(n, 1.0);
		for (std::size_t i = 0; i < n && !sigmaY.empty(); ++i)
			w[i] = sigmaY[i] > 0.0 ? 1.0 / (sigmaY[i] * sigmaY[i]) : 1.0;

		const auto [minX, maxX] = std::minmax_element(x.begin(), x.end());
		const double xMin = *minX, xMax = *maxX, range = xMax - xMin;
		if (!(range > 0.0))
		{
			result.message = "all points are at the same position";
			return result;
		}

		// Starting values: the highest point, half-maximum width, the lowest value as background
		const std::size_t top = static_cast<std::size_t>(std::max_element(y.begin(), y.end()) - y.begin());
		const double yMin = *std::min_element(y.begin(), y.end());
		const double yMax = y[top];

		if (!(yMax > yMin))
		{
			result.message = "the profile is flat - there is no peak to fit";
			return result;
		}

		double halfWidth = 0.0;
		{
			const double half = yMin + 0.5 * (yMax - yMin);
			double left = x[top], right = x[top];
			for (std::size_t i = 0; i < n; ++i)
			{
				if (y[i] >= half)
				{
					left = std::min(left, x[i]);
					right = std::max(right, x[i]);
				}
			}
			halfWidth = std::max((right - left) / 2.0, range / (2.0 * (n - 1)));
		}

		std::array<double, 4> p{ x[top], std::max(halfWidth / 1.1774, range / 50.0), yMax - yMin, yMin }; // centre, sigma, amplitude, baseline

		const auto chiSquare = [&](const std::array<double, 4>& q)
			{
				double sum = 0.0;
				for (std::size_t i = 0; i < n; ++i)
				{
					const double z = (x[i] - q[0]) / q[1];
					const double r = y[i] - (q[3] + q[2] * std::exp(-0.5 * z * z));
					sum += w[i] * r * r;
				}
				return sum;
			};

		double lambda = 1e-3;
		double chi = chiSquare(p);
		std::array<std::array<double, 4>, 4> jtj{};
		bool converged = false;

		for (int iteration = 0; iteration < 200; ++iteration)
		{
			std::array<double, 4> jtr{};
			jtj = {};

			for (std::size_t i = 0; i < n; ++i)
			{
				const double z = (x[i] - p[0]) / p[1];
				const double e = std::exp(-0.5 * z * z);
				const double model = p[3] + p[2] * e;
				const double r = y[i] - model;

				// d model / d (centre, sigma, amplitude, baseline)
				const std::array<double, 4> j
				{
					p[2] * e * z / p[1],
					p[2] * e * z * z / p[1],
					e,
					1.0
				};

				for (int a = 0; a < 4; ++a)
				{
					jtr[a] += w[i] * j[a] * r;
					for (int b = 0; b < 4; ++b)
						jtj[a][b] += w[i] * j[a] * j[b];
				}
			}

			bool improved = false;
			for (int attempt = 0; attempt < 20 && !improved; ++attempt)
			{
				auto damped = jtj;
				for (int d = 0; d < 4; ++d)
					damped[d][d] += lambda * std::max(jtj[d][d], 1e-12);

				std::array<double, 4> step{};
				if (!Detail::Solve4(damped, jtr, step))
				{
					lambda *= 10.0;
					continue;
				}

				std::array<double, 4> candidate{ p[0] + step[0], std::abs(p[1] + step[1]), p[2] + step[2], p[3] + step[3] };
				candidate[1] = std::max(candidate[1], range * 1e-4);

				const double candidateChi = chiSquare(candidate);
				if (std::isfinite(candidateChi) && candidateChi <= chi)
				{
					const double relative = (chi - candidateChi) / std::max(chi, 1e-300);
					p = candidate;
					chi = candidateChi;
					lambda = std::max(lambda / 10.0, 1e-12);
					improved = true;

					if (relative < 1e-10)
						converged = true;
				}
				else
				{
					lambda *= 10.0;
				}
			}

			if (!improved || converged)
			{
				converged = true;
				break;
			}
		}

		if (!converged)
		{
			result.message = "the fit did not converge";
			return result;
		}

		result.centre = p[0];
		result.sigma = p[1];
		result.amplitude = p[2];
		result.baseline = p[3];
		result.fwhm = 2.0 * std::sqrt(2.0 * std::log(2.0)) * p[1];

		// Goodness of fit and the centre's uncertainty
		{
			double mean = 0.0;
			for (const double v : y) mean += v;
			mean /= static_cast<double>(n);

			double total = 0.0, residual = 0.0;
			for (std::size_t i = 0; i < n; ++i)
			{
				total += (y[i] - mean) * (y[i] - mean);
				const double r = y[i] - result.Evaluate(x[i]);
				residual += r * r;
			}
			result.rSquared = total > 0.0 ? 1.0 - residual / total : 0.0;

			// Covariance = (J^T W J)^-1, scaled by the reduced chi-square
			std::array<double, 4> unit{ 1.0, 0.0, 0.0, 0.0 }, column{};
			if (Detail::Solve4(jtj, unit, column) && n > 4)
			{
				const double reducedChi = chi / static_cast<double>(n - 4);
				result.centreError = std::sqrt(std::max(0.0, column[0] * std::max(reducedChi, 1.0)));
			}
		}

		result.centreInsideScan = result.centre >= xMin && result.centre <= xMax;

		if (result.amplitude <= 0.0)
		{
			result.message = "no peak found (the fitted curve is a dip, not a peak)";
			return result;
		}

		if (result.fwhm > 4.0 * range)
		{
			result.message = "the peak is much wider than the scan - extend the scan range";
			return result;
		}

		if (!result.centreInsideScan)
		{
			result.message = "the fitted centre is outside the scanned range - extend the scan";
			return result;
		}

		if (result.rSquared < 0.5)
			result.message = "poor fit (R\xC2\xB2 below 0.5) - the profile may not be peak-shaped";

		result.ok = true;
		return result;
	}
}

#endif // !GAUSSIANFIT_H
