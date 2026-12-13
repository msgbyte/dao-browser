// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef DAO_BROWSER_HOME_DAO_HOME_PROJECT_SERVICE_H_
#define DAO_BROWSER_HOME_DAO_HOME_PROJECT_SERVICE_H_

#include <list>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/callback_list.h"
#include "base/containers/flat_set.h"
#include "base/functional/callback.h"
#include "base/functional/function_ref.h"
#include "base/memory/weak_ptr.h"
#include "base/threading/sequence_bound.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "components/keyed_service/core/keyed_service.h"
#include "dao/browser/home/dao_home_project_store.h"

namespace content {
class StoragePartition;
class WebContents;
}

namespace dao {

class DaoHomeBootstrapTransaction;

// Profile-keyed asynchronous facade for the on-disk Home project store.
class DaoHomeProjectService : public KeyedService {
 public:
  template <typename T>
  using ResultCallback = base::OnceCallback<void(base::expected<T, HomeError>)>;

  explicit DaoHomeProjectService(const base::FilePath& profile_path);
  ~DaoHomeProjectService() override;
  void Shutdown() override;

  DaoHomeProjectService(const DaoHomeProjectService&) = delete;
  DaoHomeProjectService& operator=(const DaoHomeProjectService&) = delete;

  void GetSnapshot(base::OnceCallback<void(HomeSnapshot)> callback);
  void GetFileSnapshot(const std::string& revision,
                       ResultCallback<HomeFileSnapshot> callback);
  void StageSnapshot(const std::string& base_revision,
                     const HomeFileSnapshot& files,
                     const std::string& summary,
                     ResultCallback<HomeDraft> callback);
  void GetOperation(
      const std::string& operation_id,
      base::OnceCallback<void(std::optional<HomeOperationResult>)> callback);
  void AuthorizeGrantedDraftConnectors(const std::string& draft_id,
                                       ResultCallback<void> callback);
  void SetBeforeSnapshotReplyCallbackForTesting(base::OnceClosure callback) {
    before_snapshot_reply_callback_for_testing_ = std::move(callback);
  }
  void SetBeforeBootstrapPublishReplyCallbackForTesting(
      base::OnceClosure callback) {
    before_bootstrap_publish_reply_callback_for_testing_ = std::move(callback);
  }
  void ListVersions(
      base::OnceCallback<void(std::vector<HomeVersion>)> callback);
  void ListFiles(const std::string& revision,
                 ResultCallback<std::vector<std::string>> callback);
  void ReadFile(const std::string& revision,
                const std::string& relative_path,
                ResultCallback<std::string> callback);
  void GetDraft(const std::string& draft_id,
                ResultCallback<HomeDraft> callback);
  void ReadDraftText(const std::string& base_revision,
                     const std::string& draft_id,
                     const std::string& relative_path,
                     ResultCallback<std::string> callback);
  void DiffDraft(const std::string& base_revision,
                 const std::string& draft_id,
                 ResultCallback<HomeDraftDiff> callback);
  void ReadActivePreviewFile(const std::string& draft_id,
                             const std::string& relative_path,
                             ResultCallback<std::string> callback);
  void GetConnectorBundle(const std::string& revision,
                          const std::string& connector_id,
                          ResultCallback<HomeConnectorBundle> callback);
  void GetApprovedDraftConnectorBundle(
      const std::string& draft_id,
      const std::string& connector_id,
      ResultCallback<HomeConnectorBundle> callback);
  static constexpr auto kCollectionSoftTtl = base::Minutes(30);
  static constexpr auto kCollectionHardTtl = base::Hours(6);
  enum class CollectionAge { kFresh, kStale, kExpired };
  static CollectionAge GetCollectionAge(base::Time collected_at);
  std::optional<base::Value> GetCachedCollection(const HomeCollectionKey& key,
                                                 bool* stale = nullptr);
  void CacheCollection(const HomeCollectionKey& key,
                       const base::Value& value,
                       HomeSourceWatches watches = {});
  void AgeCachedCollectionsForTesting(base::TimeDelta age) {
    for (auto& entry : collections_) {
      entry.collected_at -= age;
    }
  }
  using CollectionMatcher = base::FunctionRef<bool(const HomeCollectionKey&)>;
  // Ordinary cookie and local storage changes on watched origins only evict
  // cached results. They never end an in-progress read or a shown document.
  HomeSourceWatches WatchSourceData(content::StoragePartition* partition,
                                    const HomeCollectionKey& key);
  // A detached source page writes its own site data while it is read. Cookie
  // writes it reports through the returned hook, and its local storage writes
  // until shortly after the read ends, keep the read reusable unless another
  // page of the site could have made them. Any other change evicts.
  HomeSourceRead BeginSourceRead(const HomeSourceWatches& watches);
  // Whether the watches can keep a result current: they are connected, hold
  // the initial cookie snapshot, and saw no evicting change since `since`.
  static bool SourceUnchangedSince(const HomeSourceWatches& watches,
                                   base::TimeTicks since);
  void CheckSourceCookieExpiry();
  // Ends Home sessions for these origins after a read found the site signed
  // out. Clearing site data has the same effect.
  void InvalidateSourceSession(const std::vector<url::Origin>& origins);
  // Notified only when a source session ended. `reason` is a static string.
  using InvalidationCallback =
      base::RepeatingCallback<void(CollectionMatcher, const char* reason)>;
  base::CallbackListSubscription AddCollectionInvalidationObserver(
      InvalidationCallback callback);

  void ApplyPatch(const std::string& base_revision,
                  const std::string& patch,
                  const std::string& summary,
                  ResultCallback<HomeDraft> callback,
                  std::string agent_turn_id = {},
                  const std::string& parent_draft_id = {});
  void ReplaceFiles(
      const std::string& base_revision,
      const std::vector<std::pair<std::string, std::string>>& files,
      const std::string& summary,
      ResultCallback<HomeDraft> callback,
      std::string agent_turn_id = {},
      const std::string& parent_draft_id = {});
  void AddAsset(const std::string& base_revision,
                const std::string& relative_path,
                const std::string& base64_contents,
                const std::string& summary,
                ResultCallback<HomeDraft> callback,
                std::string agent_turn_id = {},
                const std::string& parent_draft_id = {});
  void Publish(const std::string& draft_id,
               HomeRevisionKind kind,
               ResultCallback<HomeVersion> callback,
               scoped_refptr<DaoHomeMutationLease> authorization,
               std::optional<HomeOperationRequest> operation = std::nullopt);
  void PublishPreviewedDraft(
      const HomeDraft& draft,
      HomeRevisionKind kind,
      ResultCallback<HomeVersion> callback,
      scoped_refptr<DaoHomeMutationLease> authorization,
      std::optional<HomeOperationRequest> operation = std::nullopt);
  base::expected<void, HomeError> ApprovePermission(
      const std::string& request_id,
      const base::flat_set<std::string>& selected_ids);
  void PublishApprovedDraft(
      const HomeDraft& draft,
      HomeRevisionKind kind,
      ResultCallback<HomeVersion> callback,
      scoped_refptr<DaoHomeMutationLease> authorization,
      std::optional<HomeOperationRequest> operation = std::nullopt);
  void Rollback(const std::string& base_revision,
                const std::string& target_revision,
                const std::string& summary,
                ResultCallback<HomeVersion> callback,
                scoped_refptr<DaoHomeMutationLease> authorization,
                std::optional<HomeOperationRequest> operation = std::nullopt);
  void Reset(const std::string& base_revision,
             ResultCallback<void> callback,
             scoped_refptr<DaoHomeMutationLease> authorization);
  void ExportProject(ResultCallback<std::string> callback,
                     bool current_only = false);
  void ImportProject(const std::string& base_revision,
                     const std::string& package_json,
                     const std::string& summary,
                     ResultCallback<HomeDraft> callback);
  void DiscardDraft(const std::string& draft_id, ResultCallback<void> callback);
  void GrantConnector(const std::string& connector_id,
                      ResultCallback<void> callback);
  void RevokeConnector(const std::string& connector_id,
                       ResultCallback<void> callback,
                       std::optional<std::string> base_revision = std::nullopt);

  base::expected<HomePermissionBatchRequest, HomeError> RequestPermission(
      const HomeDraft& draft,
      const base::flat_set<std::string>& connector_ids,
      scoped_refptr<DaoHomeMutationLease> agent_authorization = nullptr);
  const std::optional<HomePermissionBatchRequest>& GetPendingPermission() const;
  // Keep the requesting Agent turn alive until this exact prompt is resolved.
  using PermissionDecisionCallback =
      base::OnceCallback<void(const base::flat_set<std::string>&)>;
  void WaitForPermissionDecision(const std::string& request_id,
                                 PermissionDecisionCallback callback);
  bool CancelPermission(const std::string& request_id);
  bool IsDraftConnectorApproved(const std::string& draft_id,
                                const std::string& connector_id) const;
  base::expected<void, HomeError> MarkDraftConnectorTested(
      const std::string& draft_id,
      const std::string& connector_id);
  void BeginDraftPreview(const std::string& draft_id);
  void EndDraftPreview(const std::string& draft_id);
  void MarkDraftPreviewed(const std::string& draft_id);
  void InvalidateDraftPreview(const std::string& draft_id);
  bool IsDraftPreviewed(const std::string& draft_id) const;

  void RecordDiagnostic(HomeDiagnostic diagnostic);
  std::vector<HomeDiagnostic> GetDiagnostics(const std::string& revision) const;

  base::CallbackListSubscription AddProjectChangedObserver(
      base::RepeatingClosure callback);
  base::CallbackListSubscription AddPermissionObserver(
      base::RepeatingCallback<
          void(const std::optional<HomePermissionBatchRequest>&)> callback);

  // The one-shot bootstrap brief is intentionally kept only in this
  // UI-sequence service object. It is bound to the requesting Home document,
  // the exact external prompt that carries `claim_token`, and the Agent turn
  // started by that prompt. It is never written to disk.
  void SetHistoryBootstrapBrief(base::WeakPtr<content::WebContents> owner,
                                std::string claim_token,
                                HomeBootstrapBrief brief);
  bool ClaimHistoryBootstrap(content::WebContents* owner,
                             const std::string& claim_token,
                             const std::string& agent_turn_id);
  base::expected<HomeBootstrapBrief, HomeError> ConsumeHistoryBootstrapBrief(
      const std::string& agent_turn_id);
  base::expected<HomeBootstrapBrief, HomeError> BeginHistoryBootstrap(
      const std::string& agent_turn_id,
      const std::string& base_revision,
      scoped_refptr<DaoHomeMutationLease> turn_authorization,
      base::RepeatingCallback<bool()> owner_validator);
  using BootstrapDecisionCallback = base::OnceCallback<void(
      base::expected<base::flat_set<std::string>, HomeError>)>;
  void RequestBootstrapPermissions(const std::string& agent_turn_id,
                                   const HomeDraft& draft,
                                   std::vector<std::string> connector_ids,
                                   BootstrapDecisionCallback callback);
  void RequestBootstrapPermissionsWithProposals(
      const std::string& agent_turn_id,
      const HomeDraft& draft,
      std::vector<HomeSourceProposal> proposals,
      BootstrapDecisionCallback callback);
  void ResolveBootstrapPermissions(
      content::WebContents* owner,
      const std::string& request_id,
      base::flat_set<std::string> selected_connector_ids,
      ResultCallback<void> callback);
  std::optional<HomePermissionBatchRequest> GetPendingBootstrapPermission(
      content::WebContents* owner) const;
  base::CallbackListSubscription AddBootstrapPermissionObserver(
      base::RepeatingClosure callback);
  base::expected<void, HomeError> BeginBootstrapConnectorTest(
      const std::string& agent_turn_id,
      const std::string& draft_id,
      const std::string& connector_id);
  base::expected<void, HomeError> RecordBootstrapConnectorOutcome(
      const std::string& agent_turn_id,
      const std::string& connector_id,
      HomeConnectorTestStatus status,
      std::optional<base::Value> sample,
      std::string error_code);
  void PrepareBootstrapPreview(
      const std::string& agent_turn_id,
      const HomeDraft& draft,
      ResultCallback<HomePreviewRequirements> callback);
  base::expected<void, HomeError> CompleteBootstrapPreview(
      const std::string& agent_turn_id,
      const std::string& draft_id);
  base::expected<void, HomeError> RejectBootstrapPreview(
      const std::string& agent_turn_id,
      const std::string& draft_id);
  void PublishBootstrapDraft(const std::string& agent_turn_id,
                             const HomeDraft& draft,
                             ResultCallback<HomeVersion> callback,
                             scoped_refptr<DaoHomeMutationLease> authorization);
  bool HasActiveHistoryBootstrapForTurn(const std::string& agent_turn_id) const;
  bool OwnsBootstrapDraft(const std::string& agent_turn_id,
                          const std::string& draft_id) const;
  void CancelHistoryBootstrapForOwner(content::WebContents* owner);
  void CancelHistoryBootstrapForTurn(const std::string& agent_turn_id);
  void ClearHistoryBootstrapForOwner(content::WebContents* owner);
  void ClearHistoryBootstrapForClaim(const std::string& claim_token);
  void ClearHistoryBootstrapForTurn(const std::string& agent_turn_id);

  base::WeakPtr<DaoHomeProjectService> GetWeakPtr();

 private:
  class SourceDataObserver;
  // Drops cached results only. Shown documents and live reads are unaffected.
  void EvictCachedCollections(CollectionMatcher matches);
  // Also ends live reads and retracts shown results of the ended sessions.
  void InvalidateSessions(CollectionMatcher matches, const char* reason);
  std::unique_ptr<SourceDataObserver> source_data_observer_;
  base::RepeatingCallbackList<void(CollectionMatcher, const char*)>
      collection_invalidation_observers_;
  void NotifyProjectChanged(std::string_view changed_connector = {});
  void NotifyPermissionChanged(
      const base::flat_set<std::string>& selected_ids = {});
  void NotifyBootstrapPermissionChanged();
  bool ValidateBootstrapContext(
      const std::string& expected_turn_id,
      const std::string& expected_base_revision) const;
  base::expected<void, HomeError> RegisterBootstrapDraftForTurn(
      const std::string& agent_turn_id,
      const HomeDraft& draft);
  void NormalizeAndBindBootstrapPreview(
      const std::string& agent_turn_id,
      const HomeDraft& draft,
      ResultCallback<HomePreviewRequirements> callback);
  void FinishOrCancelBootstrap();
  static std::string DraftConnectorKey(const std::string& draft_id,
                                       const std::string& connector_id);

  base::SequenceBound<DaoHomeProjectStore> store_;
  struct HistoryBootstrapState {
    HistoryBootstrapState(base::WeakPtr<content::WebContents> owner,
                          std::string claim_token,
                          HomeBootstrapBrief brief);
    ~HistoryBootstrapState();
    HistoryBootstrapState(HistoryBootstrapState&&);
    HistoryBootstrapState& operator=(HistoryBootstrapState&&);

    base::WeakPtr<content::WebContents> owner;
    std::string claim_token;
    HomeBootstrapBrief brief;
    std::string agent_turn_id;
  };

  std::optional<HistoryBootstrapState> history_bootstrap_;
  std::unique_ptr<DaoHomeBootstrapTransaction> bootstrap_transaction_;
  std::string active_bootstrap_transaction_id_;
  HomeBootstrapBrief active_bootstrap_brief_;
  base::WeakPtr<content::WebContents> active_bootstrap_owner_;
  std::string active_bootstrap_turn_id_;
  std::string active_bootstrap_base_revision_;
  std::string current_revision_;
  // Only declared, ungranted sources on the last observed revision can be
  // reconnected without a manifest change. Invalidated on any grant change.
  base::flat_set<std::string> disconnected_connector_ids_;
  base::RepeatingCallback<bool()> active_bootstrap_owner_validator_;
  bool bootstrap_permission_preparing_ = false;
  std::optional<HomePermissionBatchRequest> bootstrap_permission_request_;
  BootstrapDecisionCallback bootstrap_decision_callback_;
  base::flat_set<std::string> bootstrap_selected_connector_ids_;
  base::flat_set<std::string> bootstrap_completed_connector_ids_;
  base::flat_set<std::string> bootstrap_successful_connector_ids_;
  std::string bootstrap_connector_test_in_flight_;
  std::optional<HomePermissionBatchRequest> pending_permission_;
  PermissionDecisionCallback permission_decision_;
  base::OneShotTimer permission_timeout_;
  std::set<std::string> approved_draft_connectors_;
  std::set<std::string> tested_draft_connectors_;
  std::set<std::string> active_preview_drafts_;
  std::set<std::string> previewed_drafts_;
  struct CachedCollection {
    HomeCollectionKey key;
    std::string json;
    base::Time collected_at;
    HomeSourceWatches watches;
  };
  std::list<CachedCollection> collections_;
  std::vector<HomeDiagnostic> diagnostics_;
  base::RepeatingClosureList project_changed_observers_;
  base::RepeatingCallbackList<void(
      const std::optional<HomePermissionBatchRequest>&)>
      permission_observers_;
  base::RepeatingClosureList bootstrap_permission_observers_;
  base::OnceClosure before_snapshot_reply_callback_for_testing_;
  base::OnceClosure before_bootstrap_publish_reply_callback_for_testing_;
  base::WeakPtrFactory<DaoHomeProjectService> weak_factory_{this};
};

}  // namespace dao

#endif  // DAO_BROWSER_HOME_DAO_HOME_PROJECT_SERVICE_H_
