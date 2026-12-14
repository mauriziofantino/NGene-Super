/* Presentation only. GPS L1 C/A and Galileo E1-B currently support PRNs 1..32;
 * identity determines position, independently of search order and outcomes. */
export function createAcquisitionTable(body) {
  const rows = new Map();
  let scope = 'gps';
  let placeholder = body.firstElementChild;
  return {
    update(acquisition, profile = {}, system = 'gps') {
      if (system !== scope) {
        for (const row of rows.values()) row.remove();
        rows.clear(); scope = system;
      }
      const prefix = {galileo:'galileo_acquisition', beidou:'beidou_acquisition'}[system] || 'acquisition';
      const identity = {galileo:'Galileo:E1B', beidou:'BeiDou:B1C'}[system] || 'GPS:L1CA';
      const results = new Map((acquisition?.results || []).map(result => [Number(result.prn), result]));
      const active = new Set(acquisition?.enabled && acquisition.searching
        ? (acquisition.current_prns?.length ? acquisition.current_prns : [acquisition.current_prn]).map(Number).filter(prn => prn > 0) : []);
      const ids = new Set(results.keys());
      for (const prn of active) ids.add(prn);
      // Reserve configured slots before completion: a newly tested PRN must not
      // insert a row above the satellite the user is reading.
      if (acquisition?.enabled) {
        const first = Number(profile[`${prefix}.first_prn`] || 1);
        const last = Number(profile[`${prefix}.last_prn`] || (system === 'beidou' ? 63 : 32));
        for (let prn = first; prn <= last; prn++) ids.add(prn);
      }
      for (const [prn, row] of rows) if (!ids.has(prn)) { row.remove(); rows.delete(prn); }
      if (ids.size) { placeholder?.remove(); placeholder = null; }
      for (const prn of [...ids].sort((a, b) => a - b)) {
        let row = rows.get(prn);
        if (!row) {
          row = document.createElement('tr'); row.dataset.satellite = `${identity}:${prn}`;
          row.tabIndex = 0;
          for (let i = 0; i < 7; i++) row.append(document.createElement('td'));
          const next = [...body.children].find(item => Number(item.firstElementChild.textContent) > prn);
          body.insertBefore(row, next || null); rows.set(prn, row);
        }
        const result = results.get(prn), searching = active.has(prn);
        row.className = searching ? 'acquisition-searching' : result?.confirmed ? 'acquisition-acquired' : '';
        const state = searching ? 'Acquisition' : result ? (result.confirmed ? 'Confirmed' : result.peak_ratio > 1 ? 'Rejected in confirmation' : 'Below threshold') : 'Waiting for acquisition';
        // Active-search telemetry has no stage/progress fields. Do not invent
        // intermediate states or present the previous round's numbers as current.
        const values = [prn, state, ...(result && !searching ? [Number(result.doppler_hz).toFixed(1), Number(result.code_phase_chips).toFixed(4), Number(result.peak_ratio).toFixed(2), `${result.successes}/4`, `${result.epoch} / ${result.first_sample}`] : Array(5).fill('—'))];
        values.forEach((value, index) => {
          const cell = row.children[index];
          // Preserve unchanged text nodes as well as focus and row identity.
          if (cell.textContent !== String(value)) cell.textContent = value;
        });
      }
      if (!ids.size) {
        if (!placeholder) {
          placeholder = document.createElement('tr');
          const cell = document.createElement('td'); cell.colSpan = 7;
          placeholder.append(cell); body.append(placeholder);
        }
        placeholder.firstElementChild.textContent = 'Start the GNSS receiver to see satellite searches.';
      }
    }
  };
}
