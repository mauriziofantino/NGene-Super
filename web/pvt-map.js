/* Receiver solutions on a local metric target or Web Mercator maps. */
export function mercator(latitude, longitude, zoom) {
  const scale=256*2**zoom,lat=Math.max(-85.05112878,Math.min(85.05112878,latitude))*Math.PI/180;
  return [(longitude+180)/360*scale,(1-Math.asinh(Math.tan(lat))/Math.PI)/2*scale];
}

// Spacing between circles and grid lines in metres, independent of map zoom.
const targetSteps = [0.05, 0.1, 0.2, 0.5, 1, 2, 5, 10, 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000];

// Rotate WGS 84 Earth-centred differences into the origin's local tangent plane.
// Longitude enters only through trig functions, including across the antimeridian.
function localProjection(origin) {
  const rad = Math.PI / 180;
  const f = 1 / 298.257223563, e2 = f * (2 - f);
  function ecef(fix) {
    const lat = fix.latitude_deg * rad, lon = fix.longitude_deg * rad;
    const h = Number.isFinite(fix.height_m) ? fix.height_m : 0;
    const n = 6378137 / Math.sqrt(1 - e2 * Math.sin(lat) ** 2);
    const r = (n + h) * Math.cos(lat);
    return [r * Math.cos(lon), r * Math.sin(lon), (n * (1 - e2) + h) * Math.sin(lat)];
  }
  const [x0, y0, z0] = ecef(origin);
  const lat = origin.latitude_deg * rad, lon = origin.longitude_deg * rad;
  return fix => {
    const [x, y, z] = ecef(fix);
    const along = (x - x0) * Math.cos(lon) + (y - y0) * Math.sin(lon);
    return [(y - y0) * Math.cos(lon) - (x - x0) * Math.sin(lon),
      (z - z0) * Math.cos(lat) - along * Math.sin(lat)];
  };
}

function drawTarget(ctx, width, height, step, project, history, marker, color) {
  const cx = width / 2, cy = height / 2;
  const halfWidth = Math.max(1, cx - (width < 400 ? 37 : 54)), halfHeight = Math.max(1, cy - 44);
  const spacing = Math.max(1, Math.min(halfWidth, halfHeight) / 3.4);
  const scale = spacing / step;
  const columns = Math.floor(halfWidth / spacing), rows = Math.floor(halfHeight / spacing);
  const line = (x, y, endX, endY) => {
    ctx.moveTo(x, y);
    ctx.lineTo(endX, endY);
  };
  ctx.save();
  ctx.translate(cx, cy);
  ctx.font = '12px system-ui';
  ctx.textBaseline = 'middle';
  ctx.fillStyle = '#b3cddd';
  ctx.strokeStyle = '#254458';
  ctx.textAlign = 'center';
  ctx.beginPath();
  const tick = i => String(Number((i * step).toFixed(2)));
  const stride = Math.ceil((ctx.measureText(tick(-columns)).width + 12) / spacing);
  for (let i = -columns; i <= columns; i++) {
    line(i * spacing, -halfHeight, i * spacing, halfHeight);
    if (i % stride === 0)
      ctx.fillText(tick(i), i * spacing, halfHeight + 13);
  }
  ctx.textAlign = 'right';
  for (let i = -rows; i <= rows; i++) {
    line(-halfWidth, -i * spacing, halfWidth, -i * spacing);
    if (i % Math.ceil(18 / spacing) === 0)
      ctx.fillText(tick(i), -halfWidth - 6, -i * spacing, cx - halfWidth - 9);
  }
  ctx.stroke();
  ctx.fillStyle = '#9bdee6';
  ctx.font = '600 13px system-ui';
  ctx.textAlign = 'center';
  ctx.fillText('X · East (m)', 0, halfHeight + 32);
  ctx.textAlign = 'left';
  ctx.fillText('Y · North (m)', 14 - cx, -halfHeight - 21);
  ctx.textAlign = 'right';
  ctx.fillText(step + ' m / ring', cx - 14, -halfHeight - 21);
  ctx.strokeStyle = '#548899';
  for (let ring = 1; ring <= 3; ring++) {
    ctx.beginPath();
    ctx.arc(0, 0, ring * spacing, 0, 2 * Math.PI);
    ctx.stroke();
  }
  ctx.beginPath();
  line(-halfWidth, 0, halfWidth, 0);
  line(0, -halfHeight, 0, halfHeight);
  ctx.strokeStyle = '#76adbb';
  ctx.stroke();
  ctx.fillStyle = '#abe1eb';
  ctx.fillRect(-2, -2, 4, 4);

  let status = '';
  if (project && marker) {
    ctx.beginPath();
    ctx.rect(-halfWidth, -halfHeight, 2 * halfWidth, 2 * halfHeight);
    ctx.clip();
    drawTrack(ctx, history, fix => {
      const [east, north] = project(fix);
      return [east * scale, -north * scale];
    });
    const [east, north] = project(marker);
    const x = east * scale, y = -north * scale;
    const outside = Math.abs(x) > halfWidth || Math.abs(y) > halfHeight;
    if (!outside) drawMarker(ctx, x, y, color);
    const metres = value => (Math.abs(value) < 0.005 ? 0 : value).toFixed(2) + ' m';
    status = 'X ' + metres(east) + ' · Y ' + metres(north);
    if (outside) status += ' · Outside target — zoom out';
  }
  ctx.restore();
  return status;
}

function drawTrack(ctx, history, point) {
  ctx.beginPath();
  let previous;
  for (const fix of history) {
    const pixel = point(fix);
    if (!previous || fix.segment !== previous.segment) ctx.moveTo(...pixel);
    else ctx.lineTo(...pixel);
    previous = fix;
  }
  ctx.lineWidth = 2;
  ctx.strokeStyle = '#e96b38';
  ctx.stroke();
}

function drawMarker(ctx, x, y, color) {
  ctx.beginPath();
  ctx.arc(x, y, 8, 0, Math.PI * 2);
  ctx.fillStyle = color;
  ctx.fill();
  ctx.strokeStyle = '#fff';
  ctx.lineWidth = 3;
  ctx.stroke();
}

export function createPvtMap(root, onWaypoint) {
  root.innerHTML='<div class="pvt-map-controls"><button type="button" data-map-in aria-label="Zoom map in">+</button><button type="button" data-map-out aria-label="Zoom map out">−</button><button type="button" data-map-follow aria-pressed="true">Follow receiver</button><label data-map-selector>Map <select aria-label="Map style"><option value="osm">OpenStreetMap</option><option value="liberty">OpenFreeMap Liberty</option><option value="positron">OpenFreeMap Positron</option><option value="buildings">OpenFreeMap 3D buildings</option><option value="track">Track only</option></select></label><span data-map-status>No position solution available</span></div><div class="pvt-map-frame"><canvas tabindex="0" aria-label="Receiver position map. Arrow keys pan, plus and minus zoom."></canvas><div class="pvt-map-vector" data-map-vector></div><a class="pvt-map-attribution" data-map-osm href="https://www.openstreetmap.org/copyright" target="_blank" rel="noopener">© OpenStreetMap contributors</a><div class="pvt-map-attribution" data-map-ofm hidden><a href="https://openfreemap.org/" target="_blank" rel="noopener">OpenFreeMap</a> &middot; <a href="https://openmaptiles.org/" target="_blank" rel="noopener">OpenMapTiles</a> &middot; <a href="https://www.openstreetmap.org/copyright" target="_blank" rel="noopener">OpenStreetMap contributors</a></div></div><p class="muted">Basemap · drag to pan, scroll to zoom. The track contains receiver solutions. Map tiles require internet access.</p>';
  const canvas=root.querySelector('canvas'),ctx=canvas.getContext('2d'),label=root.querySelector('[data-map-status]');
  if (!onWaypoint) {
    const selectorLabel = root.querySelector('[data-map-selector]');
    selectorLabel.insertAdjacentHTML('beforebegin',
      '<button type="button" data-map-recenter hidden disabled>Center on current fix</button>' +
      '<button type="button" data-map-clear disabled>Clear track</button>');
  }
  const recenterButton = root.querySelector('[data-map-recenter]');
  const clearButton = root.querySelector('[data-map-clear]');
  const followButton=root.querySelector('[data-map-follow]'),tiles=new Map();
  const maxZoom=19;
  const selector=root.querySelector('[data-map-selector]'), provider=selector.querySelector('select');
  selector.hidden=!!onWaypoint;
  const vectorHost=root.querySelector('[data-map-vector]');
  const osmCredit=root.querySelector('[data-map-osm]'), vectorCredit=root.querySelector('[data-map-ofm]');
  const preference='ngene.pvt.basemap';
  try {
    const saved=localStorage.getItem(preference);
    if (!onWaypoint && [...provider.options].some(option=>option.value===saved)) provider.value=saved;
  } catch {}
  let mapType=provider.value, vectorSession=null, vector=null, vectorStatus='';
  const hint = root.querySelector('p'), mapHint = hint.textContent;
  const mapDescription = canvas.getAttribute('aria-label');
  const zoomIn = root.querySelector('[data-map-in]'), zoomOut = root.querySelector('[data-map-out]');
  let targetLevel = targetSteps.indexOf(5), origin = null, project = null;
  function setOrigin(fix) {
    origin = fix;
    project = fix ? localProjection(fix) : null;
  }
  function configureView() {
    if (onWaypoint) return;
    const target = mapType === 'track';
    followButton.hidden = target;
    recenterButton.hidden = !target;
    zoomIn.disabled = target && targetLevel === 0;
    zoomOut.disabled = target && targetLevel === targetSteps.length - 1;
    canvas.classList.toggle('pvt-target', target);
    canvas.setAttribute('aria-label', target ?
      'Receiver target in metres. X east, Y north. Plus and minus zoom.' : mapDescription);
    if (!target) hint.textContent = mapHint;
  }
  configureView();
  function stopVector() {
    vectorSession?.abort();
    vectorSession=vector=null;
    vectorStatus='';
    delete vectorHost.dataset.state;
  }
  function markerColor() {
    return preview ? '#e98b39' : current ? '#0878da' : '#8494a0';
  }
  function vectorView() {
    return {center,zoom,history,marker:preview||position,markerColor:markerColor()};
  }
  function startVector() {
    const session = new AbortController();
    vectorSession=session;
    vectorStatus='loading';
    vectorHost.dataset.state='loading';
    import('./pvt-vector-map.js')
      .then(module => module.makeVectorMap(vectorHost,mapType,vectorView,
        (location,level) => {center=location;zoom=level;follow(false);schedule();},
        state => {
          if (session.signal.aborted) return;
          vectorStatus=state;
          vectorHost.dataset.state=state;
          if (state==='unavailable') {
            session.abort();
            vector=null;
          }
          schedule();
        },session.signal))
      .then(result => {if (!session.signal.aborted) vector=result;})
      .catch(() => {
        if (session.signal.aborted) return;
        vectorStatus='unavailable';
        vectorHost.dataset.state=vectorStatus;
        session.abort();
        schedule();
      });
  }
  provider.addEventListener('change',() => {
    stopVector();
    mapType = provider.value;
    configureView();
    try {localStorage.setItem(preference,mapType);} catch {}
    schedule();
  });
  let withheld=false, preview=null;
  let visible=false,zoom=onWaypoint?16:maxZoom,center=null,position=null,history=[],run=null,lastKey='',following=true,queued=false,drag=null,current=false,tileError=false;
  function schedule() {
    if(queued||!visible)return;
    queued=true;requestAnimationFrame(()=>{queued=false;if(visible)draw();});
  }
  function follow(value) {following=value;followButton.setAttribute('aria-pressed',String(value));}
  function changeZoom(delta) {
    if (mapType === 'track') {
      targetLevel = Math.max(0, Math.min(targetSteps.length - 1, targetLevel - delta));
      configureView();
    } else zoom = Math.max(2, Math.min(maxZoom, zoom + delta));
    schedule();
  }
  function tile(z,x,y) {
    const count=2**z;if(y<0||y>=count)return null;
    x=((x%count)+count)%count;const key=`${z}/${x}/${y}`;
    if(!tiles.has(key)) {
      const img=new Image();img.referrerPolicy='origin';
      img.onload=()=>{img.dataset.ready='1';schedule();};
      img.onerror=()=>{img.dataset.failed='1';tileError=true;schedule();};
      img.src=`https://tile.openstreetmap.org/${key}.png`;tiles.set(key,img);
      if(tiles.size>96)tiles.delete(tiles.keys().next().value);
    }
    return tiles.get(key);
  }
  if (!onWaypoint) {
    clearButton.onclick = () => {
      history = [];
      schedule();
    };
    recenterButton.onclick = () => {
      if (current && position) {
        setOrigin(position);
        schedule();
      }
    };
  }
  function draw() {
    if (!onWaypoint) {
      clearButton.disabled = history.length === 0;
      recenterButton.disabled = !current || !position;
    }
    const marker=preview||position;
    const wantsVector=mapType!=='osm' && mapType!=='track';
    if (wantsVector && center && marker && !vectorSession) startVector();
    const vectorVisible=vectorStatus==='ready'||vectorStatus==='tiles unavailable';
    canvas.hidden=vectorVisible;
    osmCredit.hidden=mapType!=='osm';
    vectorCredit.hidden=!vectorVisible;
    if (vectorVisible && marker) {
      vector?.update();
      labelPosition(marker,vectorStatus==='tiles unavailable'?'Map background partly unavailable':'');
      return;
    }
    const box=canvas.getBoundingClientRect(),w=box.width,h=box.height,dpr=devicePixelRatio||1;
    if(!w||!h)return;
    canvas.width=Math.round(w*dpr);canvas.height=Math.round(h*dpr);ctx.scale(dpr,dpr);
    ctx.fillStyle='#102537';ctx.fillRect(0,0,w,h);
    if (mapType === 'track') {
      const offset = drawTarget(ctx, w, h, targetSteps[targetLevel], project, history, marker, markerColor());
      hint.textContent = origin ?
        'Origin ' + origin.latitude_deg.toFixed(7) + '°, ' + origin.longitude_deg.toFixed(7) +
        '° · Scroll or use + and − to zoom.' :
        'Waiting for the first accepted fix to set the origin.';
      if (offset) labelPosition(marker, '', offset);
      else label.textContent = withheld ? 'Fix withheld: code position disagrees with Doppler' : 'No position solution available';
      return;
    }
    if(!center||!marker) {
      label.textContent=withheld?'Fix withheld: code position disagrees with Doppler':'No position solution available';
      ctx.fillStyle='#a9c5d7';ctx.font='15px system-ui';ctx.textAlign='center';
      ctx.fillText('Waiting for a calculated PVT position',w/2,h/2);return;
    }
    const c=mercator(center[0],center[1],zoom),left=c[0]-w/2,top=c[1]-h/2,world=256*2**zoom;
    for(let y=Math.floor(top/256);y<=Math.floor((top+h)/256);y++)
      for(let x=Math.floor(left/256);x<=Math.floor((left+w)/256);x++) {
        const img=mapType==='osm'?tile(zoom,x,y):null,px=x*256-left,py=y*256-top;
        if(img?.dataset.ready)ctx.drawImage(img,px,py,256,256);
        else {ctx.strokeStyle='#264257';ctx.strokeRect(px,py,256,256);}
      }
    const point=p=>{const v=mercator(p.latitude_deg,p.longitude_deg,zoom);let dx=v[0]-c[0];dx-=world*Math.round(dx/world);return[w/2+dx,v[1]-top];};
    drawTrack(ctx, history, point);
    if (onWaypoint && history.length === 0) {
      label.textContent = 'Select the first waypoint';
      return;
    }
    drawMarker(ctx, ...point(marker), markerColor());
    labelPosition(marker, vectorStatus==='loading'?'Loading map':
      vectorStatus==='unavailable'||(mapType==='osm'&&tileError)?'Map background unavailable':'');
  }
  function labelPosition(marker, backgroundStatus, offset) {
    const quality = preview?'Degraded position':current?'Position':'Last position';
    label.textContent=quality+': '+(offset || marker.latitude_deg.toFixed(7)+'\u00b0, '+
      marker.longitude_deg.toFixed(7)+'\u00b0 \u00b7 zoom '+Number(zoom.toFixed(1))+
      (backgroundStatus?' \u00b7 '+backgroundStatus:''));
    if(withheld)label.textContent+=' \u00b7 Omitted from track (code/Doppler disagreement)';
    canvas.dataset.latitude=String(marker.latitude_deg);canvas.dataset.longitude=String(marker.longitude_deg);
    canvas.dataset.points=String(history.length);
  }
  if (onWaypoint) {
    canvas.setAttribute('aria-label', 'Scenario map. Click to add or update a waypoint.');
    followButton.textContent = 'Center on waypoint';
    root.lastElementChild.textContent = 'Click to place a waypoint. Drag to pan and scroll to zoom.';
    canvas.addEventListener('pointerdown', event => {
      canvas.dataset.startX = event.clientX;
      canvas.dataset.startY = event.clientY;
    });
    canvas.addEventListener('pointerup', event => {
      if (!center || Math.hypot(event.clientX - Number(canvas.dataset.startX),
          event.clientY - Number(canvas.dataset.startY)) > 4) return;
      const box = canvas.getBoundingClientRect();
      const [x, y] = mercator(...center, zoom);
      const scale = 256 * 2 ** zoom;
      const targetX = x + event.clientX - box.left - box.width / 2;
      const targetY = Math.max(0, Math.min(scale, y + event.clientY - box.top - box.height / 2));
      onWaypoint(Math.atan(Math.sinh(Math.PI * (1 - 2 * targetY / scale))) * 180 / Math.PI,
        ((targetX / scale * 360 % 360 + 360) % 360) - 180);
    });
  }
  let segment=0,wasAvailable=false;
  zoomIn.onclick=()=>changeZoom(1);
  zoomOut.onclick=()=>changeZoom(-1);
  followButton.onclick=()=>{follow(true);if(position)center=[position.latitude_deg,position.longitude_deg];schedule();};
  canvas.addEventListener('wheel',event=>{event.preventDefault();changeZoom(event.deltaY<0?1:-1);},{passive:false});
  function pan(dx,dy) {
    if(!center || mapType==='track')return;
    const c=mercator(center[0],center[1],zoom),scale=256*2**zoom;
    const y=Math.max(0,Math.min(scale,c[1]+dy));
    center=[Math.atan(Math.sinh(Math.PI*(1-2*y/scale)))*180/Math.PI,(((c[0]+dx)/scale*360)%360+540)%360-180];
    follow(false);schedule();
  }
  canvas.addEventListener('pointerdown',event=>{if(mapType==='track')return;drag=[event.clientX,event.clientY];canvas.setPointerCapture(event.pointerId);});
  canvas.addEventListener('pointermove',event=>{if(!drag)return;pan(drag[0]-event.clientX,drag[1]-event.clientY);drag=[event.clientX,event.clientY];});
  canvas.addEventListener('pointerup',()=>{drag=null;});canvas.addEventListener('pointercancel',()=>{drag=null;});
  canvas.addEventListener('keydown',event=>{
    const steps={ArrowLeft:[-100,0],ArrowRight:[100,0],ArrowUp:[0,-100],ArrowDown:[0,100]};
    if(mapType!=='track' && steps[event.key]){event.preventDefault();pan(...steps[event.key]);}
    else if(['+','=','-'].includes(event.key)){event.preventDefault();changeZoom(event.key==='-'?-1:1);}
  });
  new ResizeObserver(()=>{vector?.resize();schedule();}).observe(vectorHost.parentElement);
  return {
    setVisible(value){
      if(value&&!visible&&!onWaypoint){
        zoom=maxZoom;
        follow(true);
        const marker=preview||position;
        if(marker)center=[marker.latitude_deg,marker.longitude_deg];
      }
      visible=value;
      if (!visible && vectorSession) stopVector();
      schedule();
    },
    setRoute(points, selected) {
      history = points.map(([latitude_deg, longitude_deg]) => ({latitude_deg, longitude_deg}));
      position = history[selected] ?? history.at(-1) ?? {latitude_deg: 45, longitude_deg: 9};
      if (!center || following || selected >= 0) {
        center = [position.latitude_deg, position.longitude_deg];
      }
      current = history.length > 0;
      schedule();
    },
    update(solution,runId,running) {
      if(run!==runId){stopVector();follow(true);run=runId;position=center=null;setOrigin(null);history=[];lastKey='';segment=0;wasAvailable=false;label.textContent='No position solution available';for(const key of ['latitude','longitude','points'])delete canvas.dataset[key];}
      withheld=Boolean(solution?.available&&solution.motion_inconsistent);
      const valid=!!solution?.available&&Number.isFinite(solution.latitude_deg)&&Math.abs(solution.latitude_deg)<=90&&Number.isFinite(solution.longitude_deg)&&Math.abs(solution.longitude_deg)<=180;
      preview=valid&&withheld?solution:null;
      if(preview&&(following||!center))center=[preview.latitude_deg,preview.longitude_deg];
      current=valid&&!withheld&&running;
      if(current) {
        const key=`${solution.epoch}:${solution.sample}`;
        if(key!==lastKey) {
          if(!wasAvailable)segment++;
          position={...solution,segment};history.push(position);if(history.length>600)history.shift();lastKey=key;
          if (!origin) setOrigin(position);
          if(following||!center)center=[position.latitude_deg,position.longitude_deg];
        }
      }
      if(!preview&&position&&following)center=[position.latitude_deg,position.longitude_deg];
      wasAvailable=current;schedule();
    }
  };
}
