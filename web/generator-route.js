import {createPvtMap} from './pvt-map.js';

function distance(a, b) {
  const rad = Math.PI / 180;
  const h = Math.sin((b[0] - a[0]) * rad / 2) ** 2 +
    Math.cos(a[0] * rad) * Math.cos(b[0] * rad) * Math.sin((b[1] - a[1]) * rad / 2) ** 2;
  return Math.hypot(12742000 * Math.asin(Math.sqrt(Math.min(1, h))), b[2] - a[2]);
}

export function createGeneratorRoute(root) {
  const form = root.querySelector('form');
  const list = root.querySelector('ol');
  const summary = root.querySelector('[data-route-summary]');
  const fields = form.elements;
  let points = [];
  let selected = -1;
  const map = createPvtMap(root.querySelector('[data-route-map]'), (lat, lon) => {
    fields.latitude.value = lat.toFixed(7);
    fields.longitude.value = lon.toFixed(7);
    form.requestSubmit();
  });

  function render() {
    list.replaceChildren();
    points.forEach(([lat, lon, alt], index) => {
      const row = document.createElement('li');
      const edit = document.createElement('button');
      edit.type = 'button';
      edit.textContent = `${lat.toFixed(6)}, ${lon.toFixed(6)} · ${alt} m`;
      edit.setAttribute('aria-pressed', String(index === selected));
      edit.onclick = () => {
        selected = index;
        fields.latitude.value = lat;
        fields.longitude.value = lon;
        fields.altitude.value = alt;
        render();
      };
      row.append(edit);
      list.append(row);
    });
    fields.save.textContent = selected < 0 ? 'Add waypoint' : 'Update waypoint';
    fields.remove.disabled = selected < 0;
    fields.exportRoute.disabled = !points.length;
    const metres = points.reduce((total, point, index) =>
      index ? total + distance(points[index - 1], point) : total, 0);
    const speed = fields.speed.valueAsNumber;
    summary.textContent = `${points.length} waypoints · ${(metres / 1000).toFixed(2)} km` +
      (speed > 0 ? ` · ${(metres / speed).toFixed(1)} s` : '');
    map.setRoute(points, selected);
  }

  form.onsubmit = event => {
    event.preventDefault();
    const point = [fields.latitude.valueAsNumber, fields.longitude.valueAsNumber,
      fields.altitude.valueAsNumber];
    if (selected < 0 && points.length >= 200) {
      summary.textContent = 'A route can contain up to 200 waypoints.';
      return;
    }
    if (selected < 0) points.push(point);
    else points[selected] = point;
    selected = -1;
    render();
  };
  fields.speed.oninput = render;
  fields.remove.onclick = () => {
    if (selected < 0) return;
    points.splice(selected, 1);
    selected = -1;
    render();
  };
  fields.importRoute.onchange = async () => {
    const file = fields.importRoute.files[0];
    if (!file) return;
    try {
      if (file.size > 1024 * 1024) throw new Error('Route exceeds 1 MiB.');
      const input = JSON.parse(await file.text());
      const geometry = input.type === 'Feature' ? input.geometry : input;
      const coordinates = geometry?.type === 'Point' ? [geometry.coordinates] :
        geometry?.type === 'LineString' ? geometry.coordinates : [];
      if (!Array.isArray(coordinates) || !coordinates.length || coordinates.length > 200 ||
          coordinates.some(point => !Array.isArray(point) || point.length < 2 ||
            !point.every(Number.isFinite) || Math.abs(point[0]) > 180 || Math.abs(point[1]) > 90)) {
        throw new Error('Select a GeoJSON Point or LineString with up to 200 valid waypoints.');
      }
      points = coordinates.map(([lon, lat, alt = fields.altitude.valueAsNumber]) => [lat, lon, alt]);
      const speed = input.properties?.speed_mps;
      if (Number.isFinite(speed) && speed >= 0.01) fields.speed.value = speed;
      selected = 0;
      [fields.latitude.value, fields.longitude.value, fields.altitude.value] = points[0];
      render();
    } catch (error) {
      summary.textContent = error.message;
    } finally {
      fields.importRoute.value = '';
    }
  };
  fields.exportRoute.onclick = () => {
    const geometry = points.length === 1
      ? {type: 'Point', coordinates: [points[0][1], points[0][0], points[0][2]]}
      : {type: 'LineString', coordinates: points.map(([lat, lon, alt]) => [lon, lat, alt])};
    const url = URL.createObjectURL(new Blob([JSON.stringify({type: 'Feature', geometry,
      properties: {speed_mps: fields.speed.valueAsNumber}}, null, 2)], {type: 'application/geo+json'}));
    const link = document.createElement('a');
    link.href = url;
    link.download = 'evo-route.geojson';
    link.click();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
  };
  render();
  return map;
}

