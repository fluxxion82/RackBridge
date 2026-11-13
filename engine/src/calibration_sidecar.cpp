#include "rackbridge/calibration_sidecar.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <exception>
#include "nlohmann/json.hpp"
#include "rackbridge/module_catalogue.h"

namespace rackbridge {

using json = nlohmann::json;

namespace {

constexpr size_t kMaxAbsent = 128;
constexpr size_t kMaxWarnings = 16;
constexpr size_t kMaxWarningBytes = 32;

double finite(double v) { return std::isfinite(v) ? v : 0.0; }

void readString(const json& j, const char* key, std::string& out) {
  auto it = j.find(key);
  if (it != j.end() && it->is_string()) out = it->get<std::string>();
}
void readInt(const json& j, const char* key, int lo, int hi, int& out) {
  auto it = j.find(key);
  if (it == j.end() || !it->is_number_integer()) return;
  const auto v = it->is_number_unsigned() ? int64_t(std::min<uint64_t>(it->get<uint64_t>(), uint64_t(hi) + 1)) : it->get<int64_t>();
  if (v >= lo && v <= hi) out = int(v);
}
void readDouble(const json& j, const char* key, double& out) {
  auto it = j.find(key);
  if (it == j.end() || !it->is_number()) return;
  const double v = it->get<double>();
  if (std::isfinite(v)) out = v;
}
void readPair(const json& j, const char* key, double& a, double& b) {
  auto it = j.find(key);
  if (it == j.end() || !it->is_array() || it->size() != 2 || !(*it)[0].is_number() || !(*it)[1].is_number()) return;
  const double x = (*it)[0].get<double>(), y = (*it)[1].get<double>();
  if (std::isfinite(x) && std::isfinite(y)) { a = x; b = y; }
}

}  // namespace

CalibrationSidecar sidecarFrom(const CalibrationResult& r, double a4, double requestedLo, double requestedHi) {
  CalibrationSidecar s;
  s.a4 = a4;
  s.requestedLo = requestedLo;
  s.requestedHi = requestedHi;
  s.trackedLo = r.trackedLo;
  s.trackedHi = r.trackedHi;
  s.driftCents = r.driftCents;
  s.drift = r.drift;
  for (size_t i = 0; i < r.accepted.size(); ++i)
    s.points.push_back(CalibrationSidecar::Point{r.accepted[i].volts, r.accepted[i].hz, i < r.residuals.size() ? r.residuals[i] : 0.0});
  for (const AbsentNote& a : r.absent) s.absent.push_back(CalibrationSidecar::Absent{a.note, a.reason});
  return s;
}

std::string toJson(const CalibrationSidecar& s) {
  json j;
  j["version"] = CalibrationSidecar::kVersion;
  j["date"] = s.date;
  j["outputPort"] = s.outputPort;
  j["outputPortName"] = !s.outputPortName.empty() ? s.outputPortName
                       : s.outputPort >= 1 && s.outputPort <= 8 ? "es8.out" + std::to_string(s.outputPort) : std::string();
  j["voltsFs"] = std::isfinite(s.voltsFs) ? s.voltsFs : 10.0;   // M7 Task 17a: written always
  j["inputDevice"] = s.inputDevice;
  j["inputUid"] = s.inputUid;
  j["inputChannel"] = s.inputChannel;
  j["a4"] = std::isfinite(s.a4) ? s.a4 : kDefaultA4;
  j["requested"] = json::array({finite(s.requestedLo), finite(s.requestedHi)});
  j["tracked"] = json::array({finite(s.trackedLo), finite(s.trackedHi)});
  j["driftCents"] = finite(s.driftCents);
  json drift = json::array();
  for (const auto& d : s.drift) drift.push_back(json::array({finite(d.first), finite(d.second)}));
  j["drift"] = std::move(drift);
  j["warnings"] = s.warnings;
  json points = json::array();
  for (const CalibrationSidecar::Point& p : s.points)
    points.push_back(json::array({finite(p.volts), finite(p.hz), finite(p.residualCents)}));
  j["points"] = std::move(points);
  json absent = json::array();
  for (const CalibrationSidecar::Absent& a : s.absent) absent.push_back(json{{"note", a.note}, {"reason", absentReasonName(a.reason)}});
  j["absent"] = std::move(absent);
  return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

std::optional<CalibrationSidecar> sidecarFromJson(const std::string& text, std::string& error) {
  try {
    const json j = json::parse(text);
    if (!j.is_object()) { error = "root is not a JSON object"; return std::nullopt; }
    CalibrationSidecar s;
    int version = 0;
    readInt(j, "version", 0, 1000, version);
    if (version != CalibrationSidecar::kVersion) { error = "unsupported sidecar version"; return std::nullopt; }
    readString(j, "date", s.date);
    readInt(j, "outputPort", 0, 8, s.outputPort);
    readString(j, "outputPortName", s.outputPortName);
    if (s.outputPortName.empty() && s.outputPort >= 1) s.outputPortName = "es8.out" + std::to_string(s.outputPort);
    double voltsFs = 10.0;   // M7 Task 17a: absent (a v0.1 or Task 16 sidecar), not a number or out of range: 10 V
    readDouble(j, "voltsFs", voltsFs);
    if (voltsFs >= kMinGenericVolts && voltsFs <= kMaxGenericVolts) s.voltsFs = voltsFs;
    readString(j, "inputDevice", s.inputDevice);
    readString(j, "inputUid", s.inputUid);
    readInt(j, "inputChannel", 0, 1024, s.inputChannel);
    double a4 = kDefaultA4;
    readDouble(j, "a4", a4);
    if (a4 >= kMinA4 && a4 <= kMaxA4) s.a4 = a4;   // no table has another A4: a 0 would make the curve infinite
    readPair(j, "requested", s.requestedLo, s.requestedHi);
    readPair(j, "tracked", s.trackedLo, s.trackedHi);
    readDouble(j, "driftCents", s.driftCents);
    if (auto it = j.find("drift"); it != j.end() && it->is_array())
      for (const json& d : *it) {
        if (s.drift.size() >= CalibrationSidecar::kMaxDrift) break;
        if (!d.is_array() || d.size() != 2 || !d[0].is_number() || !d[1].is_number()) continue;
        const double t = d[0].get<double>(), c = d[1].get<double>();
        if (std::isfinite(t) && std::isfinite(c)) s.drift.emplace_back(t, c);
      }
    if (auto it = j.find("warnings"); it != j.end() && it->is_array())
      for (const json& w : *it) {
        if (s.warnings.size() >= kMaxWarnings) break;
        if (w.is_string() && !w.get<std::string>().empty() && w.get<std::string>().size() <= kMaxWarningBytes)
          s.warnings.push_back(w.get<std::string>());
      }
    if (auto it = j.find("points"); it != j.end() && it->is_array())
      for (const json& p : *it) {
        if (s.points.size() >= CalibrationSidecar::kMaxPoints) break;
        if (!p.is_array() || p.size() != 3 || !p[0].is_number() || !p[1].is_number() || !p[2].is_number()) continue;
        const CalibrationSidecar::Point pt{p[0].get<double>(), p[1].get<double>(), p[2].get<double>()};
        if (std::isfinite(pt.volts) && std::isfinite(pt.hz) && std::isfinite(pt.residualCents)) s.points.push_back(pt);
      }
    if (auto it = j.find("absent"); it != j.end() && it->is_array())
      for (const json& a : *it) {
        if (s.absent.size() >= kMaxAbsent) break;
        if (!a.is_object()) continue;
        int note = -1;
        readInt(a, "note", 0, kTableNotes - 1, note);
        std::string reason;
        readString(a, "reason", reason);
        const auto r = absentReasonFromName(reason);
        if (note >= 0 && r) s.absent.push_back(CalibrationSidecar::Absent{note, *r});
      }
    error.clear();
    return s;
  } catch (const std::exception& e) {
    error = e.what();
    return std::nullopt;
  }
}

}  // namespace rackbridge
