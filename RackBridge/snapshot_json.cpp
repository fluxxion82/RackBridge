#include "snapshot_json.h"

#include <cmath>

#include "nlohmann/json.hpp"

namespace rackbridge::plugin {

namespace {

using json = nlohmann::json;

json optionalString(const std::optional<std::string>& s) { return s ? json(*s) : json(nullptr); }

json nullIfEmpty(const std::string& s) { return s.empty() ? json(nullptr) : json(s); }

// A number or null; a non-finite number is null too (JSON has no NaN).
json optionalNumber(const std::optional<double>& v) { return v && std::isfinite(*v) ? json(*v) : json(nullptr); }

// Schema 7: an embedded JSON text (studioJson's) as an object; an unparsable text as null.
json embedded(const std::string& text)
{
  json j = json::parse(text, nullptr, false);
  return j.is_discarded() ? json(nullptr) : j;
}

json ownerJson(const std::optional<SnapshotData::Owner>& o)
{
  return o ? json{{"instanceId", o->instanceId}, {"label", o->label}, {"role", o->role}, {"signal", o->signal}} : json(nullptr);
}

json studioJsonOf(const SnapshotData::Studio& st)
{
  json j;
  j["json"] = embedded(st.json);
  json devices = json::array();
  for (const SnapshotData::StudioDevice& d : st.devices)
    devices.push_back({{"id", d.id}, {"uid", d.uid}, {"name", d.name}, {"status", d.status}, {"error", d.error}});
  j["devices"] = std::move(devices);
  json ports = json::array();
  for (const SnapshotData::Port& p : st.ports)
    ports.push_back({{"name", p.name},
                     {"label", p.label},
                     {"kind", p.kind},
                     {"module", p.module},
                     {"device", p.device},
                     {"channel", p.channel},
                     {"voltsFs", optionalNumber(p.voltsFs)},
                     {"verified", p.verified},
                     {"available", p.available},
                     {"reserved", optionalString(p.reserved)},
                     {"owner", ownerJson(p.owner)}});
  j["ports"] = std::move(ports);
  json unresolved = json::object();
  for (const auto& [name, reason] : st.unresolved)
    unresolved[name] = reason;
  j["unresolved"] = std::move(unresolved);
  j["recovery"] = st.recovery ? embedded(*st.recovery) : json(nullptr);
  j["refused"] = nullIfEmpty(st.refused);
  j["check"] = st.check ? json{{"serial", st.check->first}, {"error", st.check->second}} : json(nullptr);
  return j;
}

// [[volts, cents], ...]
json curve(const std::vector<std::pair<double, double>>& points)
{
  json a = json::array();
  for (const auto& [volts, cents] : points)
    a.push_back(json::array({volts, cents}));
  return a;
}

json routesJson(const std::vector<SnapshotData::Route>& routes)
{
  json a = json::array();
  for (const SnapshotData::Route& r : routes)
    a.push_back({{"id", r.id},           {"source", r.source},     {"dest", r.dest},     {"index", r.index},
                 {"mode", r.mode},       {"quantize", r.quantize}, {"on", r.on},         {"amount", r.amount},
                 {"offset", r.offset},   {"slewMs", r.slewMs}});
  return a;
}

// {"lfo": [two], "env": [two]}, the keys of the saved state (config.cpp modJson).
json modulatorsJson(const SnapshotData::Modulators& m)
{
  json lfo = json::array();
  for (const SnapshotData::Lfo& l : m.lfo)
    lfo.push_back({{"shape", l.shape},
                   {"rateMode", l.rateMode},
                   {"rateHz", l.rateHz},
                   {"division", l.division},
                   {"divisionKind", l.divisionKind},
                   {"phase", l.phase},
                   {"polarity", l.polarity},
                   {"width", l.width},
                   {"resetOnTransport", l.resetOnTransport},
                   {"resetOnNote", l.resetOnNote}});
  json env = json::array();
  for (const SnapshotData::Env& e : m.env)
    env.push_back({{"trigger", e.trigger},
                   {"attackMs", e.attackMs},
                   {"decayMs", e.decayMs},
                   {"releaseMs", e.releaseMs},
                   {"sustain", e.sustain},
                   {"curve", e.curve},
                   {"input", e.input},
                   {"inputPort", nullIfEmpty(e.inputPort)},
                   {"thresholdV", e.thresholdV},
                   {"division", e.division},
                   {"divisionKind", e.divisionKind},
                   {"resetOnTransport", e.resetOnTransport}});
  return {{"lfo", std::move(lfo)}, {"env", std::move(env)}};
}

json inputsJson(const SnapshotData::Inputs& in)
{
  json j;
  j["allowed"] = in.allowed;
  j["enabled"] = in.enabled;
  j["on"] = in.on;
  j["error"] = nullIfEmpty(in.error);
  j["skipped"] = nullIfEmpty(in.skipped);
  j["notice"] = nullIfEmpty(in.notice);
  j["asking"] = in.asking;
  j["lost"] = in.lost;
  j["nonFinite"] = in.nonFinite;
  json ports = json::array();
  for (const auto& p : in.ports)
  {
    const auto& m = p.meter;
    const auto& t = p.trim;
    ports.push_back({{"name", p.name},
                     {"label", p.label},
                     {"channel", p.channel},
                     {"meter", {{"peak", m.peak},           {"volts", m.volts},     {"clip", m.clip},
                                {"delivered", m.delivered}, {"trimmed", m.trimmed}, {"readers", m.readers}}},
                     {"trim", t ? json{{"gain", t->gain}, {"offset", t->offset}, {"reference", t->reference}, {"date", t->date},
                                       {"checkMv", t->checkMv}}
                                : json(nullptr)}});
  }
  j["ports"] = std::move(ports);
  return j;
}

json trimJson(const SnapshotData::TrimRun& t)
{
  json j;
  j["inputPort"] = optionalString(t.inputPort);
  j["referencePort"] = optionalString(t.referencePort);
  j["phase"] = t.phase;
  j["step"] = t.step;
  j["of"] = t.of;
  j["volts"] = t.volts;
  j["error"] = nullIfEmpty(t.error);
  j["errorDetail"] = nullIfEmpty(t.errorDetail);
  j["atVolts"] = t.atVolts;
  j["residualMv"] = t.residualMv;
  j["result"] = t.result ? json{{"gain", t.result->gain}, {"offset", t.result->offset}, {"checkMv", t.result->checkMv}}
                         : json(nullptr);
  return j;
}

json calibrationJson(const SnapshotData::Calibration& c)
{
  json j;
  j["voice"] = c.voice ? json(*c.voice) : json(nullptr);
  j["phase"] = c.phase;
  j["asking"] = c.asking;
  json inputs = json::array();
  for (const auto& in : c.inputs)
    inputs.push_back({{"device", in.device}, {"uid", in.uid}, {"channels", in.channels}});
  j["inputs"] = std::move(inputs);
  if (c.listen)
    j["listen"] = {{"uid", c.listen->uid},     {"channel", c.listen->channel}, {"level", c.listen->level},
                   {"peaks", c.listen->peaks}, {"hz", c.listen->hz},           {"clarity", c.listen->clarity},
                   {"state", c.listen->state}};
  else
    j["listen"] = nullptr;
  if (c.sweep)
    j["sweep"] = {{"step", c.sweep->step}, {"of", c.sweep->of},          {"volts", c.sweep->volts},
                  {"hz", c.sweep->hz},     {"points", curve(c.sweep->points)}, {"drift", c.sweep->drift}};
  else
    j["sweep"] = nullptr;
  if (c.result)
  {
    json absent = json::array();
    for (const auto& a : c.result->absent)
      absent.push_back({{"note", a.note}, {"reason", a.reason}, {"volts", a.volts}});
    j["result"] = {{"firstNote", c.result->firstNote}, {"lastNote", c.result->lastNote},
                   {"worstCents", c.result->worstCents}, {"driftCents", c.result->driftCents},
                   {"trackedLo", c.result->trackedLo}, {"trackedHi", c.result->trackedHi},
                   {"absent", std::move(absent)},      {"warnings", c.result->warnings}};
  }
  else
    j["result"] = nullptr;
  j["error"] = nullIfEmpty(c.error);
  j["errorDetail"] = nullIfEmpty(c.errorDetail);
  j["holder"] = c.holder ? json{{"instanceId", c.holder->instanceId}, {"voice", c.holder->voice}, {"label", c.holder->label}}
                         : json(nullptr);
  if (c.library)
  {
    const SnapshotData::Calibration::Library& l = *c.library;
    j["library"] = {{"name", l.name},
                    {"imported", l.imported},
                    {"outputPort", optionalString(l.outputPort)},
                    {"date", l.date},
                    {"a4", l.a4},
                    {"trackedLo", l.trackedLo},
                    {"trackedHi", l.trackedHi},
                    {"driftCents", l.driftCents},
                    {"worstCents", l.worstCents},
                    {"absent", l.absent},
                    {"warnings", l.warnings},
                    {"points", curve(l.points)}};
  }
  else
    j["library"] = nullptr;
  return j;
}

}  // namespace

std::vector<SnapshotData::Port> studioPorts(const Studio& studio, const StudioTable& table)
{
  const auto moduleOf = [&studio](int m) -> const StudioModule* {
    return m >= 0 && size_t(m) < studio.modules.size() ? &studio.modules[size_t(m)] : nullptr;
  };
  std::vector<SnapshotData::Port> ports;
  for (const TableOutput& t : table.outputs())
  {
    SnapshotData::Port p;
    p.name = t.name;
    p.label = t.label;
    p.kind = t.kind == JackKind::Gate ? "gate" : t.kind == JackKind::Cv12 ? "cv12" : "level";
    const StudioModule* m = moduleOf(t.module);
    p.module = m ? m->id : std::string();
    p.device = t.device;
    p.channel = t.channel;
    if (t.kind == JackKind::Level)
      p.voltsFs = t.voltsFs;
    p.verified = m && moduleTypeInfo(m->type).verified;
    p.available = t.available;
    if (!t.reserved.empty())
      p.reserved = t.reserved;
    else if (!t.available)
      p.reserved = kNotMappedReason;
    ports.push_back(std::move(p));
  }
  for (const TableInput& t : table.inputs())
  {
    SnapshotData::Port p;
    p.name = t.name;
    p.label = t.label;
    p.kind = "input";
    const StudioModule* m = moduleOf(t.module);
    p.module = m ? m->id : std::string();
    p.device = t.device;
    p.channel = t.channel;
    p.voltsFs = t.voltsFs;
    p.verified = m && moduleTypeInfo(m->type).verified;
    p.available = t.available;
    if (!t.dc)
      p.reserved = kAcCoupledReason;
    else if (!t.available)
      p.reserved = kNotMappedReason;
    ports.push_back(std::move(p));
  }
  return ports;
}

std::string snapshotJson(const SnapshotData& s)
{
  json j;
  j["schema"] = 7;
  j["instanceId"] = s.instanceId;
  j["hostSampleRate"] = s.hostSampleRate;
  j["hostBlockSize"] = s.hostBlockSize;
  j["lastBlockFrames"] = s.lastBlockFrames;
  j["lastCycleOffset"] = s.lastCycleOffset;
  j["stateLoads"] = s.stateLoads;
  j["restoreSerial"] = s.restoreSerial;
  j["commandError"] = s.commandError.empty() ? json(nullptr) : json(s.commandError);

  json inst;
  inst["version"] = s.instance.version;
  inst["role"] = s.instance.role;
  inst["label"] = s.instance.label;
  inst["labelFollowsTrack"] = s.instance.labelFollowsTrack;
  inst["clock"] = {{"clockPort", optionalString(s.instance.clockPort)},
                   {"runPort", optionalString(s.instance.runPort)},
                   {"resetPort", optionalString(s.instance.resetPort)}};
  json voice;
  voice["mode"] = s.instance.voice.mode;
  voice["legato"] = s.instance.voice.legato;
  voice["voices"] = s.instance.voice.voices;
  json slots = json::array();
  for (const auto& v : s.instance.voice.slots)
    slots.push_back({{"pitchPort", optionalString(v.pitchPort)}, {"gatePort", optionalString(v.gatePort)}, {"table", v.table},
                     {"tableOutput", optionalString(v.tableOutput)}, {"tableVoltsFs", v.tableVoltsFs},
                     {"auxPort", optionalString(v.auxPort)}});
  voice["slots"] = std::move(slots);
  voice["velocityPort"] = optionalString(s.instance.voice.velocityPort);
  voice["velocityRange"] = s.instance.voice.velocityRange;
  voice["modPort"] = optionalString(s.instance.voice.modPort);
  voice["modSource"] = s.instance.voice.modSource;
  voice["routes"] = routesJson(s.instance.voice.routes);
  voice["mod"] = modulatorsJson(s.instance.voice.mod);
  inst["voice"] = std::move(voice);
  json cvSlots = json::array();
  for (const auto& c : s.instance.cv)
    cvSlots.push_back({{"port", optionalString(c.port)}, {"range", c.range}, {"slewMs", c.slewMs}});
  inst["cv"] = {{"slots", std::move(cvSlots)}, {"routes", routesJson(s.instance.cvRoutes)}, {"mod", modulatorsJson(s.instance.cvMod)}};
  json outputPorts = json::array();
  for (const std::string& port : s.instance.mixer.outputPorts)
    outputPorts.push_back(nullIfEmpty(port));
  inst["mixer"] = {{"outputPorts", std::move(outputPorts)},
                   {"routes", routesJson(s.instance.mixer.routes)},
                   {"mod", modulatorsJson(s.instance.mixer.mod)}};
  j["instance"] = std::move(inst);
  json errors = json::object();
  for (const auto& [signal, reason] : s.portErrors)
    errors[signal] = reason;
  j["portErrors"] = std::move(errors);

  const SnapshotData::Bridge& b = s.bridge;
  json bj;
  bj["state"] = b.state;
  bj["device"] = b.device;
  bj["error"] = b.error;
  bj["warning"] = b.warning;
  bj["sampleRate"] = b.sampleRate;
  bj["bufferFrames"] = b.bufferFrames;
  bj["generation"] = b.generation;
  bj["instances"] = b.instances;
  bj["clocks"] = b.clocks;
  bj["renderOrder"] = b.renderOrder;
  bj["late"] = b.late;
  bj["lateAnchors"] = b.lateAnchors;
  bj["dropped"] = b.dropped;
  bj["overloads"] = b.overloads;
  bj["badCycles"] = b.badCycles;
  bj["pushFailures"] = b.pushFailures;
  bj["zombies"] = b.zombies;
  bj["cycles"] = b.cycles;
  bj["rejected"] = b.rejected;
  bj["refused"] = b.refused;
  bj["fenced"] = b.fenced;
  bj["clockActive"] = b.clockActive;
  bj["evicted"] = b.evicted;
  bj["restartRequested"] = b.restartRequested;
  bj["rewinds"] = b.rewinds;
  bj["registryRevision"] = b.registryRevision;
  bj["foreign"] = b.foreign;   // Task 15a
  bj["commonDelayMs"] = b.commonDelayMs;
  bj["deltaMs"] = b.deltaMs;
  bj["liveBlocksHeld"] = b.liveBlocksHeld;
  bj["cuts"] = b.cuts;
  bj["cutFenced"] = b.cutFenced;
  {   // Task 15c
    const SnapshotData::Bridge::CutRecord& r = b.cutRecord;
    bj["cutRecord"] = {{"eligibleCuts", r.eligibleCuts},
                       {"eligibleDiscards", r.eligibleDiscards},
                       {"events", r.events},
                       {"failingCuts", r.failingCuts},
                       {"failingDiscards", r.failingDiscards},
                       {"failingBy", {{"invalidContinuous", r.failingBy.invalidContinuous},
                                      {"invalidTimeout", r.failingBy.invalidTimeout},
                                      {"continuousReanchor", r.failingBy.continuousReanchor},
                                      {"pendingFull", r.failingBy.pendingFull},
                                      {"unplaceable", r.failingBy.unplaceable},
                                      {"overBound", r.failingBy.overBound}}},
                       {"overBound", r.overBound},
                       {"unanchoredOther", r.unanchoredOther},
                       {"cutFenced", r.cutFenced},
                       {"rendererDropped", r.rendererDropped},
                       {"mismatched", r.mismatched},
                       {"rewindDropped", r.rewindDropped},
                       {"undecidedCuts", r.undecidedCuts},
                       {"undecidedDiscards", r.undecidedDiscards},
                       {"untrackedCuts", r.untrackedCuts},
                       {"untrackedDiscards", r.untrackedDiscards}};
    bj["unanchored"] = b.unanchored;
  }
  {   // Task 15c (GD-3)
    json rs = json::array();
    for (const SnapshotData::Bridge::Restart& r : b.restarts)
      rs.push_back({{"attempt", r.attempt},
                    {"cause", r.cause},
                    {"device", r.device},
                    {"detail", r.detail},
                    {"fromGeneration", r.fromGeneration},
                    {"toGeneration", r.toGeneration},
                    {"result", r.result}});
    bj["restarts"] = std::move(rs);
  }
  bj["liveDevice"] = b.liveDevice;   // schema 7
  bj["liveError"] = b.liveError;
  bj["liveRate"] = b.liveRate;
  bj["liveBufferFrames"] = b.liveBufferFrames;
  bj["residuals"] = b.residuals;
  bj["deviceNotices"] = b.deviceNotices;
  if (b.lastEviction)
    bj["lastEviction"] = {{"port", b.lastEviction->port},
                          {"instanceId", b.lastEviction->instanceId},
                          {"label", b.lastEviction->label},
                          {"reason", b.lastEviction->reason}};
  else
    bj["lastEviction"] = nullptr;
  j["bridge"] = std::move(bj);

  const SnapshotData::Timeline& t = s.timeline;   // Task 15a
  j["timeline"] = {{"held", t.held},
                   {"reason", t.reason},
                   {"locks", t.locks},
                   {"losses", t.losses},
                   {"maxBlocksPerCycle", t.maxBlocksPerCycle},
                   {"lastLoss", t.lastLoss},
                   {"lossesBy", {{"noRecord", t.lossesBy.noRecord},
                                 {"newTimeline", t.lossesBy.newTimeline},
                                 {"rewind", t.lossesBy.rewind},
                                 {"stale", t.lossesBy.stale},
                                 {"dropout", t.lossesBy.dropout},
                                 {"mismatch", t.lossesBy.mismatch}}},
                   {"tap", {{"before", t.tap.before}, {"after", t.tap.after}}},
                   {"liveBreaks", t.liveBreaks},
                   {"liveGeneration", t.liveGeneration},
                   {"liveGaps", t.liveGaps},
                   {"filter", {{"liveReanchors", t.filter.liveReanchors},
                               {"liveOutliers", t.filter.liveOutliers},
                               {"deviceReanchors", t.filter.deviceReanchors},
                               {"deviceOutliers", t.filter.deviceOutliers},
                               {"liveLargeOutliers", t.filter.liveLargeOutliers},
                               {"tapEarlyStarts", t.filter.tapEarlyStarts},
                               {"livePeriodPpm", t.filter.livePeriodPpm},
                               {"liveLastRestart", t.filter.liveLastRestart}}}};

  json outputTrims = json::object();
  for (const auto& [port, trim] : s.config.outputTrims)
    outputTrims[port] = {{"scale", trim.first}, {"offset", trim.second}};
  json deviceTrimMs = json::object();
  for (const auto& [device, ms] : s.config.deviceTrimMs)
    deviceTrimMs[device] = ms;
  json deviceBufferFrames = json::object();
  for (const auto& [device, frames] : s.config.deviceBufferFrames)
    deviceBufferFrames[device] = frames;
  j["config"] = {{"trimMs", s.config.trimMs}, {"outputTrims", std::move(outputTrims)}, {"deviceTrimMs", std::move(deviceTrimMs)},
                 {"deviceBufferFrames", std::move(deviceBufferFrames)}};
  j["studio"] = studioJsonOf(s.studio);
  j["instanceDevice"] = s.instanceDevice;
  j["liveDevice"] = {{"uid", s.liveDevice.uid}, {"name", s.liveDevice.name}, {"channel", s.liveDevice.channel}};
  j["producer"] = {{"overflow", s.producer.overflow}, {"activeVoices", s.producer.activeVoices},
                   {"settingsPushFailures", s.producer.settingsPushFailures}};
  j["test"] = s.test ? json{{"port", s.test->port}, {"volts", s.test->volts}, {"pending", s.test->pending}} : json(nullptr);
  j["calibrations"] = s.calibrations;
  j["calibration"] = calibrationJson(s.calibration);
  j["inputs"] = inputsJson(s.inputs);
  json outputVolts = json::object();
  for (const auto& [port, volts] : s.mod.outputVolts)
    outputVolts[port] = optionalNumber(volts);
  j["mod"] = {{"routeClips", s.mod.routeClips},
              {"outputClips", s.mod.outputClips},
              {"dropped", s.mod.dropped},
              {"values", s.mod.values ? json(*s.mod.values) : json(nullptr)},
              {"phases", s.mod.phases ? json(*s.mod.phases) : json(nullptr)},
              {"stages", s.mod.stages ? json(*s.mod.stages) : json(nullptr)},
              {"rates", s.mod.rates ? json(*s.mod.rates) : json(nullptr)},
              {"seq", s.mod.seq ? json(*s.mod.seq) : json(nullptr)},
              {"outputVolts", std::move(outputVolts)}};
  j["trim"] = trimJson(s.trim);

  json devices = json::array();
  for (const SnapshotData::Detected& d : s.devices)
    devices.push_back({{"uid", d.uid}, {"name", d.name}, {"outputs", d.outputs}, {"inputs", d.inputs}, {"rate", d.rate},
                       {"outputNames", d.outputNames}, {"inputNames", d.inputNames}});
  j["devices"] = std::move(devices);
  return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

}  // namespace rackbridge::plugin
