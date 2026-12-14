/* MapLibre is served with the console, and loads only when a vector map is visible. */
const styleRoot = 'https://tiles.openfreemap.org/styles/';
const vectorStyles = {
  liberty: 'liberty',
  positron: 'positron',
  buildings: 'bright'
};
let library;

function loadLibrary() {
  if (!library) {
    library = (async () => {
      const css = document.createElement('link');
      css.rel = 'stylesheet';
      css.href = '/maplibre-gl.css';
      const stylesheet = new Promise((resolve, reject) => {
        css.addEventListener('load', resolve, {once:true});
        css.addEventListener('error', reject, {once:true});
      });
      document.head.append(css);
      try {
        const [maplibre] = await Promise.all([import('/maplibre-gl.mjs'), stylesheet]);
        maplibre.setWorkerUrl(new URL('/maplibre-gl-worker.mjs', location.href).href);
        return maplibre;
      } catch (error) {
        css.remove();
        throw error;
      }
    })().catch(error => {
      library = null;
      throw error;
    });
  }
  return library;
}

function trackFeatures({history, marker, markerColor}) {
  const features = [];
  let previous, run = [];
  const appendLine = () => {
    if (run.length > 1)
      features.push({type:'Feature', properties:{},
        geometry:{type:'LineString',coordinates:run}});
  };
  for (const point of history) {
    if (previous?.segment !== point.segment) {
      appendLine();
      run = [];
    }
    let longitude = point.longitude_deg;
    if (run.length) longitude += 360 * Math.round((run.at(-1)[0] - longitude) / 360);
    run.push([longitude, point.latitude_deg]);
    previous = point;
  }
  appendLine();
  if (marker) features.push({type:'Feature',properties:{color:markerColor},
    geometry:{type:'Point',coordinates:[marker.longitude_deg, marker.latitude_deg]}});
  return {type:'FeatureCollection', features};
}

function addBuildings(map) {
  const style = map.getStyle();
  const building = style.layers.find(layer => layer['source-layer'] === 'building');
  if (!building) return;
  const label = style.layers.find(layer => layer.type === 'symbol' && layer.layout?.['text-field']);
  map.addLayer({
    id:'ngene-buildings', type:'fill-extrusion', source:building.source,
    'source-layer':'building', minzoom:15,
    filter:['!=', ['get','hide_3d'], true],
    paint:{
      'fill-extrusion-height':['coalesce',['get','render_height'],0],
      'fill-extrusion-base':['coalesce',['get','render_min_height'],0],
      'fill-extrusion-color':'#bdc9ce',
      'fill-extrusion-opacity':0.82
    }
  },label?.id);
}

/** Load one selected basemap. Its controller owns the lifetime of the WebGL context. */
export async function makeVectorMap(host, choice, read, onPan, onState, signal) {
  const {Map} = await loadLibrary();
  if (signal.aborted) return null;
  const initial = read();
  const buildings = choice === 'buildings';
  const map = new Map({
    container:host, style:styleRoot + vectorStyles[choice],
    center:[initial.center[1],initial.center[0]], zoom:initial.zoom-1,
    minZoom:1, maxZoom:18, pitch:buildings?48:0, maxPitch:buildings?65:0,
    dragRotate:buildings, pitchWithRotate:buildings, attributionControl:false,
    // These sources are operated by OpenFreeMap. The receiver API stays on localhost.
    transformRequest(url) {
      if (!url.startsWith('https://tiles.openfreemap.org/')) throw Error('Unsupported map origin');
      return {url, credentials:'omit'};
    }
  });
  let loaded = false, previous;
  const timeout = setTimeout(() => onState('unavailable'), 12000);
  const update = () => {
    if (!loaded) return;
    const state = read();
    if (state.center) {
      const center = map.getCenter();
      if (Math.abs(center.lat-state.center[0]) > 1e-8 ||
          Math.abs(center.lng-state.center[1]) > 1e-8 || Math.abs(map.getZoom()+1-state.zoom) > 1e-5) {
        map.jumpTo({center:[state.center[1],state.center[0]],zoom:state.zoom-1});
      }
    }
    if (!previous || previous.historyLength!==state.history.length ||
        previous.historyLast!==state.history.at(-1) || previous.marker!==state.marker ||
        previous.markerColor!==state.markerColor) {
      map.getSource('ngene-track').setData(trackFeatures(state));
      previous={historyLast:state.history.at(-1),historyLength:state.history.length,
        marker:state.marker,markerColor:state.markerColor};
    }
  };
  map.on('move',event => {
    if (!event.originalEvent) return;
    const center = map.getCenter();
    onPan([center.lat,center.wrap().lng],map.getZoom()+1);
  });
  map.on('moveend',event => {
    if (!event.originalEvent) return;
    const center = map.getCenter();
    onPan([center.lat,center.wrap().lng],map.getZoom()+1);
  });
  map.on('error',() => {
    if (loaded) onState('tiles unavailable');
  });
  map.on('load',() => {
    clearTimeout(timeout);
    if (buildings) addBuildings(map);
    map.addSource('ngene-track',{type:'geojson',data:trackFeatures(read())});
    map.addLayer({id:'ngene-line', type:'line', source:'ngene-track',
      filter:['==',['geometry-type'],'LineString'],
      paint:{'line-color':'#e96b38','line-width':3}});
    map.addLayer({id:'ngene-position', type:'circle', source:'ngene-track',
      filter:['==',['geometry-type'],'Point'], paint:{
        'circle-radius':8, 'circle-color':['get','color'],
        'circle-stroke-color':'white', 'circle-stroke-width':3
      }});
    loaded=true;
    host.dataset.buildings = map.getLayer('ngene-buildings') ? 'true' : 'false';
    onState('ready');
    update();
  });
  signal.addEventListener('abort',() => {
    clearTimeout(timeout);
    map.remove();
    delete host.dataset.buildings;
  },{once:true});
  return {update, resize:()=>map.resize()};
}
