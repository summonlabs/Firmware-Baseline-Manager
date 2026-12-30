// Copyright 2026 Summon Software Labs
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "check.hpp"
#include "support.hpp"

// What the contract cases share: baselines small enough to read, and evidence for
// them.
namespace contract {

using namespace fbm_test;

inline ComponentRequirement component(const char* name, const char* approved,
                                      std::vector<const char*> rollback = {},
                                      FreshnessBound freshness = FreshnessBound::unbounded()) {
  ComponentRequirement out{.component = FirmwareComponentId{name},
                           .approved_version = version(approved)};
  out.conformant_versions = {version(approved)};
  for (const char* target : rollback) {
    out.rollback_targets.push_back(version(target));
  }
  out.freshness = freshness;
  return out;
}

inline HardwareSelector selector(const char* hardware_class, const char* model = nullptr) {
  HardwareSelector out;
  out.hardware_class = HardwareClassId{hardware_class};
  if (model != nullptr) {
    out.model = HardwareModelId{model};
  }
  return out;
}

inline BaselineDraft draft(const char* id, std::vector<HardwareSelector> selectors,
                           std::vector<ComponentRequirement> components) {
  BaselineDraft out;
  out.id = BaselineId{id};
  out.title = "contract";
  out.selectors = std::move(selectors);
  out.components = std::move(components);
  out.gate.required_stages = StageIndex{3};
  return out;
}

inline CompatibilityRule rule(const char* id, const char* trigger, const char* low,
                              const char* high) {
  CompatibilityRule out;
  out.id = RuleId{id};
  out.when_component = FirmwareComponentId{trigger};
  out.when_versions = range(low, high);
  out.reason = "contract";
  return out;
}

inline std::unique_ptr<BaselineManager> open_manager(const std::filesystem::path& directory,
                                                     const Timestamp& now = base_time()) {
  auto opened = BaselineManager::open(manager_options(directory, true, now));
  CHECK_OK(opened);
  return opened.take();
}

inline Baseline publish(BaselineManager& manager, const BaselineDraft& policy,
                        const Timestamp& now = base_time()) {
  auto defined = manager.define_baseline(policy, context_at(now, "req-define"));
  CHECK_OK(defined);
  auto published = manager.publish_baseline(defined.value().id, defined.value().generation,
                                            context_at(now, "req-publish"));
  CHECK_OK(published);
  return published.value();
}

inline HardwareProfile profile(const char* hardware_class, const char* model,
                               std::optional<std::uint32_t> revision) {
  HardwareProfile out;
  out.hardware_class = HardwareClassId{hardware_class};
  out.model = HardwareModelId{model};
  if (revision.has_value()) {
    out.revision = HardwareRevision{*revision};
  }
  return out;
}

inline EvaluationRequest question(const char* asset, const Timestamp& now = base_time()) {
  EvaluationRequest request;
  request.asset = AssetId{asset};
  request.now = now;
  request.gates = open_gates();
  return request;
}

inline Cohort authorized_cohort(BaselineManager& manager, const char* id, const Baseline& baseline,
                                const char* asset, const Timestamp& now = base_time()) {
  CohortDraft cohort;
  cohort.id = CohortId{id};
  cohort.baseline = baseline.id;
  cohort.baseline_generation = baseline.generation;
  cohort.members = {AssetId{asset}};
  auto created = manager.create_cohort(cohort, context_at(now, "req-create"));
  CHECK_OK(created);
  auto authorized = manager.authorize_cohort(created.value().id, created.value().revision,
                                             context_at(now, "req-authorize"));
  CHECK_OK(authorized);
  return authorized.value();
}

}  // namespace contract
