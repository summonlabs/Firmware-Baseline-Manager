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
// Cohorts and authorizations: what was granted, to whom, and until when.

#include "contract/world.hpp"

using namespace contract;

namespace {

struct Staged {
  std::unique_ptr<BaselineManager> manager;
  Baseline baseline;
  Cohort cohort;
};

// One drifted asset in one authorized cohort.
Staged staged(const std::string& name) {
  Staged out;
  out.manager = open_manager(scratch_directory(name));
  out.baseline = publish(*out.manager, draft("gpu-all", {selector("gpu")},
                                             {component("bmc", "2.4.1", {"2.3.9"})}));
  CHECK_OK(observe_profile(*out.manager, AssetId{"node-01"}, profile("gpu", "h100", 2u),
                           ObservationSequence{1}, base_time()));
  CHECK_OK(observe_component(*out.manager, AssetId{"node-01"}, "bmc", version("2.5.0"),
                             ObservationSequence{2}, base_time()));
  out.cohort = authorized_cohort(*out.manager, "wave-1", out.baseline, "node-01");
  return out;
}

ConformanceState state_of(const BaselineManager& manager) {
  auto verdict = manager.evaluate(question("node-01"));
  CHECK_OK(verdict);
  return verdict.value().state;
}

}  // namespace

FBM_TEST(a_retried_authorization_is_the_grant_that_was_made) {
  Staged world = staged("cohort-retry");
  auto first = world.manager->authorize_rollout(world.cohort.id, world.cohort.revision,
                                                context_at(base_time(), "req-1"));
  CHECK_OK(first);
  const CommitSequence sequence = world.manager->commit_sequence();
  auto retried = world.manager->authorize_rollout(world.cohort.id, world.cohort.revision,
                                                  context_at(at(1769904000ull + 5), "req-1"));
  CHECK_OK(retried);
  CHECK_EQ(retried.value().to_string(), first.value().to_string());
  CHECK_EQ(world.manager->commit_sequence(), sequence);
  auto back = world.manager->authorize_rollback(world.cohort.id, world.cohort.revision,
                                                context_at(base_time(), "req-2"));
  CHECK_OK(back);
  auto back_again = world.manager->authorize_rollback(world.cohort.id, world.cohort.revision,
                                                      context_at(at(1769904000ull + 5), "req-2"));
  CHECK_OK(back_again);
  CHECK_EQ(back_again.value().to_string(), back.value().to_string());
  CHECK_EQ(world.manager->snapshot().authorizations.size(), std::size_t{2});
}

FBM_TEST(another_grant_under_the_same_request_is_refused) {
  Staged world = staged("cohort-reuse");
  CHECK_OK(world.manager->authorize_rollout(world.cohort.id, world.cohort.revision,
                                            context_at(base_time(), "req-1")));
  CHECK_ERROR(world.manager->authorize_rollback(world.cohort.id, world.cohort.revision,
                                                context_at(base_time(), "req-1")),
              ErrorCode::AuthorityReplayedToken);
}

FBM_TEST(an_unsigned_token_is_compared_in_full) {
  Staged world = staged("cohort-forged");
  auto token = world.manager->authorize_rollout(world.cohort.id, world.cohort.revision,
                                                context_at(base_time(), "req-1"));
  CHECK_OK(token);
  const std::string scope = "cohort/wave-1/rollout";
  CHECK_OK(world.manager->verify_token(token.value(), scope, world.cohort.plan, base_time()));
  const auto refused = [&](const AuthorizationToken& forged) {
    CHECK_ERROR(world.manager->verify_token(forged, scope, world.cohort.plan, base_time()),
                ErrorCode::AuthorityNotAuthorized);
  };
  AuthorizationToken other_baseline = token.value();
  other_baseline.binding.baseline = BaselineId{"cpu-all"};
  other_baseline.binding.baseline_generation = BaselineGeneration{77};
  refused(other_baseline);
  AuthorizationToken other_expiry = token.value();
  other_expiry.binding.expiry = Expiry::at(at(4000000000ull));
  refused(other_expiry);
  AuthorizationToken other_commit = token.value();
  other_commit.binding.commit_sequence = CommitSequence{1};
  refused(other_commit);
}

FBM_TEST(a_draft_cohort_can_be_cancelled) {
  const std::filesystem::path directory = scratch_directory("cohort-cancel");
  {
    auto manager = open_manager(directory);
    const Baseline baseline =
        publish(*manager, draft("gpu-all", {selector("gpu")}, {component("bmc", "2.4.1")}));
    CohortDraft cohort;
    cohort.id = CohortId{"wave-1"};
    cohort.baseline = baseline.id;
    cohort.baseline_generation = baseline.generation;
    cohort.members = {AssetId{"node-01"}};
    auto created = manager->create_cohort(cohort, context_at(base_time()));
    CHECK_OK(created);
    auto cancelled = manager->cancel_cohort(cohort.id, created.value().revision,
                                            context_at(base_time()));
    CHECK_OK(cancelled);
    CHECK_EQ(cancelled.value().state, CohortState::Cancelled);
    CHECK_ERROR(manager->authorize_cohort(cohort.id, cancelled.value().revision,
                                          context_at(base_time())),
                ErrorCode::InvalidArgument);
  }
  auto manager = open_manager(directory);
  REQUIRE(manager->cohorts().size() == 1u);
  CHECK_EQ(manager->cohorts().front().state, CohortState::Cancelled);
  // A cancelled cohort states its authorization in full or not at all.
  Cohort partial = manager->cohorts().front();
  partial.plan = PlanId{"plan-1"};
  Diagnostics diagnostics;
  CHECK(!partial.validate({}, diagnostics).has_value());
}

FBM_TEST(a_cohort_is_authorized_for_the_generation_it_names) {
  auto manager = open_manager(scratch_directory("cohort-generation"));
  const BaselineDraft policy = draft("gpu-all", {selector("gpu")}, {component("bmc", "2.4.1")});
  const Baseline baseline = publish(*manager, policy);
  CohortDraft cohort;
  cohort.id = CohortId{"wave-1"};
  cohort.baseline = baseline.id;
  cohort.baseline_generation = baseline.generation;
  cohort.members = {AssetId{"node-01"}};
  auto created = manager->create_cohort(cohort, context_at(base_time()));
  CHECK_OK(created);
  publish(*manager, draft("gpu-all", {selector("gpu")}, {component("bmc", "2.5.0")}));
  CHECK_ERROR(manager->authorize_cohort(cohort.id, created.value().revision,
                                        context_at(base_time())),
              ErrorCode::AuthorityStaleGeneration);
}

FBM_TEST(a_baseline_that_is_not_published_authorizes_nothing) {
  auto manager = open_manager(scratch_directory("cohort-unpublished"));
  auto defined = manager->define_baseline(
      draft("gpu-all", {selector("gpu")}, {component("bmc", "2.4.1")}), context_at(base_time()));
  CHECK_OK(defined);
  CohortDraft cohort;
  cohort.id = CohortId{"wave-1"};
  cohort.baseline = defined.value().id;
  cohort.baseline_generation = defined.value().generation;
  cohort.members = {AssetId{"node-01"}};
  auto created = manager->create_cohort(cohort, context_at(base_time()));
  CHECK_OK(created);
  CHECK_ERROR(manager->authorize_cohort(cohort.id, created.value().revision,
                                        context_at(base_time())),
              ErrorCode::PolicyNoApplicableBaseline);
  CHECK_OK(manager->publish_baseline(defined.value().id, defined.value().generation,
                                     context_at(base_time())));
  CHECK_OK(manager->authorize_cohort(cohort.id, created.value().revision, context_at(base_time())));
}

FBM_TEST(a_fenced_plan_is_not_pending) {
  Staged world = staged("cohort-fenced");
  CHECK_EQ(state_of(*world.manager), ConformanceState::PendingRollout);
  CHECK_OK(world.manager->authorize_rollback(world.cohort.id, world.cohort.revision,
                                             context_at(base_time(), "req-1")));
  CHECK_EQ(state_of(*world.manager), ConformanceState::PendingRollback);
  // Any policy change fences both.
  publish(*world.manager, draft("cpu-all", {selector("cpu")}, {component("bmc", "9.0.0")}));
  CHECK_EQ(state_of(*world.manager), ConformanceState::Drifted);
  auto rollout = world.manager->rollout_eligibility(question("node-01"));
  CHECK_OK(rollout);
  CHECK_EQ(rollout.value().eligibility, Eligibility::Eligible);
}

FBM_TEST(a_cancelled_cohort_leaves_no_rollback_behind) {
  Staged world = staged("cohort-cancelled");
  CHECK_OK(world.manager->authorize_rollback(world.cohort.id, world.cohort.revision,
                                             context_at(base_time(), "req-1")));
  auto paused = world.manager->pause_cohort(world.cohort.id, world.cohort.revision,
                                            context_at(base_time()));
  CHECK_OK(paused);
  CHECK_OK(world.manager->cancel_cohort(world.cohort.id, paused.value().revision,
                                        context_at(base_time())));
  CHECK_EQ(state_of(*world.manager), ConformanceState::Drifted);
}
