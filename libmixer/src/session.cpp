#include "tormix/mixer/session.hpp"

#include <format>

namespace tormix {

namespace {
constexpr std::size_t kMaxLog = 200;

bool isLinkParam(std::string_view id) { return id.starts_with("input.") && id.ends_with(".link"); }
}  // namespace

MixerSession::MixerSession(std::unique_ptr<IMixerBackend> backend) : backend_(std::move(backend)) {}

MixerSession::~MixerSession() { stop(); }

std::expected<void, Error> MixerSession::start() { return backend_->start(); }

void MixerSession::stop() {
  if (backend_) backend_->stop();
}

std::vector<BackendEvent> MixerSession::update() {
  std::vector<BackendEvent> events;
  backend_->poll(events);
  for (auto& e : events) {
    if (auto* c = std::get_if<ConnectedEvent>(&e)) {
      // Another device than before: the scene last recalled was on that one.
      if (c->model.info.id != lastDevice_) lastScene_.clear();
      model_ = c->model;
      for (const auto& [id, p] : c->model.params) model_->refreshBlockedChoices(id);
      lastDevice_ = model_->info.id;
      held_.clear();
      meters_.clear();
      scenes_.clear();
      addLog(LogEvent::Level::Info, std::format("connected: {} ({})", model_->info.name, model_->info.id));
    } else if (auto* v = std::get_if<ValueChangedEvent>(&e)) {
      if (!model_ || v->deviceId != model_->info.id) continue;
      if (held_.contains(v->paramId)) continue;  // the surface owns this value right now
      if (auto* p = model_->find(v->paramId)) p->value = v->value;
      if (isLinkParam(v->paramId)) model_->refreshStereoPairs();
      model_->refreshLabel(v->paramId);
      model_->refreshBlockedChoices(v->paramId);
    } else if (auto* d = std::get_if<DisconnectedEvent>(&e)) {
      addLog(LogEvent::Level::Warn, std::format("disconnected: {}", d->reason));
      model_.reset();
      held_.clear();
      meters_.clear();
      scenes_.clear();  // read again when it comes back
    } else if (auto* l = std::get_if<LogEvent>(&e)) {
      addLog(l->level, l->message);
    } else if (auto* sc = std::get_if<ScenesEvent>(&e)) {
      if (model_ && sc->deviceId == model_->info.id) scenes_ = sc->scenes;
    } else if (auto* se = std::get_if<SceneEvent>(&e)) {
      if (!model_ || se->deviceId != model_->info.id) continue;
      const char* what = se->kind == SceneEvent::Kind::Stored    ? "stored"
                         : se->kind == SceneEvent::Kind::Deleted ? "deleted"
                                                                 : "recalled";
      if (se->kind != SceneEvent::Kind::Deleted) lastScene_ = se->scene;
      else if (lastScene_ == se->scene) lastScene_.clear();
      addLog(LogEvent::Level::Info, std::format("scene {}: {}", what, se->scene));
    } else if (auto* mt = std::get_if<MetersEvent>(&e)) {
      if (!model_ || mt->deviceId != model_->info.id) continue;
      for (const auto& lv : mt->levels) meters_.insert_or_assign(lv.id, lv.level);
    }
  }
  return events;
}

const Param* MixerSession::param(std::string_view id) const { return model_ ? model_->find(id) : nullptr; }

std::optional<float> MixerSession::getFloat(std::string_view id) const {
  const auto* p = param(id);
  if (!p) return std::nullopt;
  if (const auto* f = std::get_if<float>(&p->value)) return *f;
  return std::nullopt;
}

std::optional<float> MixerSession::meter(std::string_view id) const {
  auto it = meters_.find(id);
  if (it == meters_.end()) return std::nullopt;
  return it->second;
}

std::expected<void, Error> MixerSession::set(std::string_view id, ParamValue value) {
  if (!model_) return std::unexpected(Error{Error::Code::NotConnected, "no device"});
  auto* p = model_->find(id);
  if (!p) return std::unexpected(Error{Error::Code::NotFound, std::format("unknown parameter '{}'", id)});
  if (p->info.readOnly) return std::unexpected(Error{Error::Code::InvalidArgument, "read-only parameter"});
  if (const auto* f = std::get_if<float>(&value); f && p->info.kind == ParamKind::Enum)
    if (const auto i = enumIndex(*f, p->info.enumLabels.size()); i && *i < p->info.enumBlocked.size() && !p->info.enumBlocked[*i].empty())
      return std::unexpected(Error{Error::Code::InvalidArgument, p->info.enumBlocked[*i]});
  auto result = backend_->set(model_->info.id, id, value);
  if (!result) {
    addLog(LogEvent::Level::Error, std::format("set {} failed: {}", id, result.error().message));
    return result;
  }
  p->value = std::move(value);
  if (isLinkParam(id)) model_->refreshStereoPairs();
  model_->refreshLabel(id);
  return {};
}

std::expected<void, Error> MixerSession::storeScene(std::string_view name) {
  if (!model_) return std::unexpected(Error{Error::Code::NotConnected, "no device"});
  auto r = backend_->storeScene(name);
  if (!r) addLog(LogEvent::Level::Error, std::format("store scene {} failed: {}", name, r.error().message));
  return r;
}

std::expected<void, Error> MixerSession::recallScene(std::string_view name) {
  if (!model_) return std::unexpected(Error{Error::Code::NotConnected, "no device"});
  auto r = backend_->recallScene(name);
  if (!r) addLog(LogEvent::Level::Error, std::format("recall scene {} failed: {}", name, r.error().message));
  return r;
}

std::expected<void, Error> MixerSession::deleteScene(std::string_view name) {
  if (!model_) return std::unexpected(Error{Error::Code::NotConnected, "no device"});
  auto r = backend_->deleteScene(name);
  if (!r) addLog(LogEvent::Level::Error, std::format("delete scene {} failed: {}", name, r.error().message));
  return r;
}

void MixerSession::beginEdit(std::string_view id) { held_.emplace(id); }

void MixerSession::endEdit(std::string_view id) {
  if (auto it = held_.find(id); it != held_.end()) held_.erase(it);
}

void MixerSession::addLog(LogEvent::Level level, std::string text) {
  log_.push_back({level, std::move(text)});
  while (log_.size() > kMaxLog) log_.pop_front();
}

}  // namespace tormix
