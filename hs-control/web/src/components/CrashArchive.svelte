<script lang="ts">
  import StoredCrashes from './StoredCrashes.svelte';
  import { onDestroy } from "svelte";
  import {
    parseExportJson,
    groupByFingerprint,
    filterRows,
    paginateGroups,
    paginateOccurrences,
    type CrashRow,
  } from "../lib/crashArchive";

  let errorMessage = $state.raw<string | null>(null);
  let rows = $state.raw<CrashRow[]>([]);
  let currentPage = $state.raw(0);
  let drilldownPage = $state.raw(0);
  let filterRelease = $state.raw("");
  let openOnlyFilter = $state.raw(false);
  let fileInputEl: HTMLInputElement | undefined = $state.raw(undefined);

  let drillKey = $state.raw<string | null>(null);
  let reader: FileReader | null = null;

  const visible = $derived(filterRows(rows, { release: filterRelease, openOnly: openOnlyFilter }));
  const pageResult = $derived(paginateGroups(groupByFingerprint(visible), currentPage));
  const drilldownResult = $derived(
    drillKey === null ? null : paginateOccurrences(visible, drillKey, drilldownPage));

  function cancelRead() {
    if (!reader) return;
    reader.onload = reader.onerror = null;
    reader.abort();
    reader = null;
  }
  function resetView() { currentPage = 0; drillKey = null; drilldownPage = 0; }
  function clearState() { cancelRead(); rows = []; errorMessage = null; resetView(); }
  function fail() {
    errorMessage = "Invalid export";
    if (fileInputEl) fileInputEl.value = "";
  }
  function handleClear() {
    clearState();
    filterRelease = "";
    openOnlyFilter = false;
    if (fileInputEl) fileInputEl.value = "";
  }
  function handleFileSelect(e: Event) {
    clearState();
    const file = (e.currentTarget as HTMLInputElement).files?.[0];
    if (!file) return;
    if (fileInputEl) fileInputEl.value = "";
    if (!/\.json$/i.test(file.name) || file.size > 4 * 1024 * 1024) return fail();
    const r = (reader = new FileReader());
    r.onload = () => { reader = null; try { rows = parseExportJson(r.result as string); } catch { fail(); } };
    r.onerror = fail;
    r.readAsText(file);
  }
  function openDrilldown(fingerprint: string) {
    drillKey = fingerprint;
    drilldownPage = 0;
  }

  function closeDrilldown() {
    drillKey = null;
    drilldownPage = 0;
  }

  onDestroy(cancelRead);
</script>

<section class="panel">
  <h2>Crash Archive Review</h2>

  <div class="row">
    <label for="crash-export-file">Load projected Spire crash export JSON (max 4 MiB)</label>
    <input
      bind:this={fileInputEl}
      id="crash-export-file"
      type="file"
      accept=".json"
      onchange={handleFileSelect}
    />
    <button type="button" onclick={handleClear}>Clear</button>
  </div>

  {#if errorMessage}
    <p class="error">{errorMessage}</p>
  {/if}

  {#if rows.length > 0}
    <div class="row">
      <label for="filter-release">Filter release (exact)</label>
      <input
        id="filter-release"
        type="text"
        value={filterRelease}
        oninput={(e) => { filterRelease = (e.target as HTMLInputElement).value; resetView(); }}
      />
      <label>
        <input
          type="checkbox"
          checked={openOnlyFilter}
          onchange={(e) => { openOnlyFilter = (e.target as HTMLInputElement).checked; resetView(); }}
        />
        Open only
      </label>
    </div>

    <p>{pageResult.totalGroups} groups, page {pageResult.page + 1} of {pageResult.totalPages}</p>

    <div class="row">
      {#if pageResult.page > 0}
        <button type="button" onclick={() => currentPage = pageResult.page - 1}>Prev</button>
      {/if}
      {#if pageResult.page < pageResult.totalPages - 1}
        <button type="button" onclick={() => currentPage = pageResult.page + 1}>Next</button>
      {/if}
    </div>

    <table>
      <thead>
        <tr>
          <th>Fingerprint</th>
          <th>Total</th>
          <th>Open</th>
          <th>Resolved</th>
          <th>Last Seen</th>
          <th>Releases</th>
          <th></th>
        </tr>
      </thead>
      <tbody>
        {#each pageResult.items as group (group.key)}
          <tr>
            <td>{group.fingerprint || "(empty)"}</td>
            <td>{group.totalCount}</td>
            <td>{group.openCount}</td>
            <td>{group.resolvedCount}</td>
            <td>{group.lastSeen}</td>
            <td>{group.releases.join(", ")}</td>
            <td><button type="button" onclick={() => openDrilldown(group.key)}>Details</button></td>
          </tr>
        {/each}
      </tbody>
    </table>

    {#if drillKey !== null && drilldownResult}
      {#key drillKey}
      <details open>
        <summary>Occurrences for {drillKey.startsWith("row-") ? "(empty)" : drillKey}</summary>
        <p>{drilldownResult.totalGroups} occurrences, page {drilldownResult!.page + 1} of {drilldownResult.totalPages}</p>
        <div class="row">
          {#if drilldownResult.page > 0}
            <button type="button" onclick={() => drilldownPage = drilldownResult!.page - 1}>Prev</button>
          {/if}
          {#if drilldownResult.page < drilldownResult.totalPages - 1}
            <button type="button" onclick={() => drilldownPage = drilldownResult!.page + 1}>Next</button>
          {/if}
          <button type="button" onclick={closeDrilldown}>Close</button>
        </div>
        <table>
          <thead>
            <tr>
              <th>ID</th>
              <th>State</th>
              <th>Release</th>
              <th>Time</th>
            </tr>
          </thead>
          <tbody>
            {#each drilldownResult.items as occ (occ.id)}
              <tr>
                <td>{occ.id}</td>
                <td>{occ.resolved === 1 ? "Resolved" : "Open"}</td>
                <td>{occ.server_version}</td>
                <td>{occ.created_at}</td>
              </tr>
            {/each}
          </tbody>
        </table>
      </details>
      {/key}
    {/if}
  {/if}
</section>
{#key rows}<StoredCrashes {rows} />{/key}
