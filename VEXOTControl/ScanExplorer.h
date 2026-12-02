#pragma once
#ifndef SCANEXPLORER_H
#define SCANEXPLORER_H

// Scan explorer: looks at a saved measurement as a whole.
//  - heatmap of all spectra (stage position x energy, log counts per second)
//  - an energy band (dragged on the heatmap or chosen as an element line)
//    and its background-subtracted count rate versus position, with a
//    Gaussian fit giving the best position for that element
//  - the spectrum of the selected point
// It can follow a running measurement and offer to move the scanned axis
// to the fitted centre.

#include "wx/wx.h"
#include "wx/weakref.h"

#include <functional>
#include <memory>
#include <vector>

#include "ScanData.h"
#include "GaussianFit.h"

#include "src/img/logo.xpm"

class cPreviewPanel;

class ScanExplorerFrame final : public wxFrame
{
public:
	// Moves `axisNumber` (SettingsVariables::MotorsNames) to `position`.
	// Returns false and a reason if the move can't be started.
	using MoveRequest = std::function<bool(int axisNumber, double position, wxString& reason)>;

	ScanExplorerFrame(wxWindow* parent, bool darkMode, MoveRequest moveRequest);

	void OpenFolder(const wxString& folder);

	// Panels call back into the frame
	void OnBandChangedFromHeatmap(double fromKeV, double toKeV);
	void SelectPoint(int pointIndex);

	struct Palette
	{
		wxColour window, card, text, muted, grid, accent, fit, point, warning, good;
	};
	auto GetPalette() const -> const Palette& { return m_Palette; }

private:
	void BuildUi();
	void RefreshScanList(bool keepSelection);
	void LoadSelectedScan();
	void LoadNewPoints();
	void UpdateEverything();
	void UpdateProfileAndFit();
	void UpdateSpectrum();
	void UpdateResultText();
	void SetBand(double fromKeV, double toKeV, bool fromElementChoice);
	void ChooseDefaultBand();
	void FillElementChoice();

	void OnBrowse(wxCommandEvent& evt);
	void OnReload(wxCommandEvent& evt);
	void OnScanChoice(wxCommandEvent& evt);
	void OnElementChoice(wxCommandEvent& evt);
	void OnBandFieldsEntered(wxCommandEvent& evt);
	void OnOptionChanged(wxCommandEvent& evt);
	void OnMove(wxCommandEvent& evt);
	void OnFollowTimer(wxTimerEvent& evt);

	auto AxisLabel() const -> wxString;

private:
	MoveRequest m_MoveRequest{};
	Palette m_Palette{};
	bool m_Dark{ false };

	wxString m_Folder{};
	std::vector<ScanData::ScanInfo> m_Scans{};
	ScanData::Scan m_Scan{};

	double m_BandFrom{ 0.0 }, m_BandTo{ 0.0 };
	int m_SelectedPoint{ -1 };
	bool m_SpectrumRangePending{ false }; // zoom the spectrum to the heatmap's range once data is in

	// Profile of the band (one entry per point, in scan order)
	std::vector<double> m_ProfileX{}, m_ProfileY{}, m_ProfileError{};
	GaussianFit::Result m_Fit{};
	double m_TotalCountsBestPosition{ 0.0 };
	bool m_HasTotalCountsBest{ false };

	/* Controls */
	wxTextCtrl* m_FolderText{};
	wxChoice* m_ScanChoice{};
	wxCheckBox* m_FollowCheck{};
	wxChoice* m_ElementChoice{};
	wxTextCtrl* m_BandFromText{}, * m_BandToText{};
	wxCheckBox* m_NetCheck{};
	wxStaticText* m_ScanInfoText{};
	wxStaticText* m_ResultText{};
	wxStaticText* m_ResultNote{};
	wxButton* m_MoveButton{};

	class HeatmapPanel* m_Heatmap{};
	class ProfilePanel* m_Profile{};
	cPreviewPanel* m_Spectrum{};

	std::vector<std::pair<wxString, double>> m_ElementLines{}; // label, keV

	wxTimer m_FollowTimer{};
};

#endif // !SCANEXPLORER_H
