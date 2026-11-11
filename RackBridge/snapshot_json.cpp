#include "snapshot_json.h"

#include <cmath>

#include "nlohmann/json.hpp"

namespace rackbridge::plugin {

namespace {

using json = nlohmann::json;

json optionalString(const std::optional<std::string>& s) { return s ? json(*s) : json(nullptr); }

json nullIfEmpty(const std::string& s) { return s.empty() ? json(nullptr) : json(s); }

// M6: numbers or null, index for index; a non-finite number is null too (JSON has no NaN).
template <size_t N>
json optionalNumbers(const std::array<std::optional<double>, N>& a)
{
  json out = json::array();
  for (const std::optional<double>& v : a)
    out.push_back(v && std::isfinite(*v) ? json(*v) : json(nullptr));
  return out;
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
  j["notice"] = nullIfEmpty(in.notice);
  j["asking"] = in.asking;
  j["lost"] = in.lost;
  j["nonFinite"] = in.nonFinite;
  j["channels"] = in.channels;
  json meters = json::array();
  for (const auto& m : in.meters)
    meters.push_back({{"peak", m.peak},           {"volts", m.volts},     {"clip", m.clip},
                      {"delivered", m.delivered}, {"trimmed", m.trimmed}, {"readers", m.readers}});
  j["meters"] = std::move(meters);
  json trims = json::array();
  for (const auto& t : in.trims)
    trims.push_back(t ? json{{"gain", t->gain}, {"offset", t->offset}, {"reference", t->reference}, {"date", t->date},
                             {"checkMv", t->checkMv}}
                      : json(nullptr));
  j["trims"] = std::move(trims);
  return j;
}

json trimJson(const SnapshotData::TrimRun& t)
{
  json j;
  j["input"] = t.input ? json(*t.input) : json(nullptr);
  j["reference"] = t.reference ? json(*t.reference) : json(nullptr);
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

std::string snapshotJson(const SnapshotData& s)
{
  json j;
  j["schema"] = 6;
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
                     {"tableOutput", optionalString(v.tableOutput)}, {"auxPort", optionalString(v.auxPort)}});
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
  inst["mixer"] = {{"outputs", s.instance.mixer.outputs},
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
                               {"tapEarlyStarts", t.filter.tapEarlyStarts}}}};

  j["config"] = {{"deviceName", s.config.deviceName}, {"es5Enabled", s.config.es5Enabled}, {"trimMs", s.config.trimMs},
                 {"es8OutScale", s.config.es8OutScale}, {"es8OutOffset", s.config.es8OutOffset}};
  j["producer"] = {{"overflow", s.producer.overflow}, {"activeVoices", s.producer.activeVoices},
                   {"settingsPushFailures", s.producer.settingsPushFailures}};
  j["test"] = s.test ? json{{"out", s.test->out}, {"volts", s.test->volts}, {"pending", s.test->pending}} : json(nullptr);
  j["calibrations"] = s.calibrations;
  j["calibration"] = calibrationJson(s.calibration);
  j["inputs"] = inputsJson(s.inputs);
  j["mod"] = {{"routeClips", s.mod.routeClips},
              {"outputClips", s.mod.outputClips},
              {"dropped", s.mod.dropped},
              {"values", s.mod.values ? json(*s.mod.values) : json(nullptr)},
              {"phases", s.mod.phases ? json(*s.mod.phases) : json(nullptr)},
              {"stages", s.mod.stages ? json(*s.mod.stages) : json(nullptr)},
              {"rates", s.mod.rates ? json(*s.mod.rates) : json(nullptr)},
              {"seq", s.mod.seq ? json(*s.mod.seq) : json(nullptr)},
              {"outputVolts", optionalNumbers(s.mod.outputVolts)}};
  j["trim"] = trimJson(s.trim);

  json ports = json::array();
  for (const SnapshotData::Port& p : s.ports)
  {
    json e;
    e["id"] = p.id;
    if (p.owner)
      e["owner"] = {{"instanceId", p.owner->instanceId}, {"label", p.owner->label}, {"role", p.owner->role}, {"signal", p.owner->signal}};
    else
      e["owner"] = nullptr;
    e["reserved"] = optionalString(p.reserved);
    ports.push_back(std::move(e));
  }
  j["ports"] = std::move(ports);

  json devices = json::array();
  for (const auto& d : s.devices)
    devices.push_back(d);
  j["devices"] = std::move(devices);
  return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

}  // namespace rackbridge::plugin
