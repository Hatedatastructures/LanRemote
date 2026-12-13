'use strict';
const Viewport = document.getElementById('viewport');
let DocumentMode = 'fit', Zoom = 1, Follow = false;
function LayoutVideo() {
  if (!Video.videoWidth || !Video.videoHeight) return;
  const Ratio = Video.videoWidth / Video.videoHeight;
  if (DocumentMode === 'cover' && Zoom <= 1.001) {
    Video.style.width = '100%';
    Video.style.height = '100%';
    Video.style.objectFit = 'cover';
    return;
  }
  Video.style.objectFit = 'contain';
  let Width = DocumentMode === 'pixel' ? Video.videoWidth / devicePixelRatio : Viewport.clientWidth;
  if (DocumentMode === 'fit' || DocumentMode === 'cover') Width = Math.min(Width, Viewport.clientHeight * Ratio);
  Width = Math.max(1, Width * Zoom);
  Video.style.width = Width + 'px';
  Video.style.height = (Width / Ratio) + 'px';
}
function SetViewport(Mode,Factor,Track) {
  DocumentMode = ['fit','cover','width','pixel'].includes(Mode) ? Mode : 'fit';
  Zoom = Math.max(0.5,Math.min(4,Number(Factor)||1));
  Follow = !!Track;
  if (typeof CachedRect !== 'undefined') CachedRect = null;
  LayoutVideo();
}
function ZoomAt(Factor,CenterX,CenterY) {
  const Before = Video.getBoundingClientRect();
  if (!Before.width || !Before.height) return;
  const U=(CenterX-Before.left)/Before.width,V=(CenterY-Before.top)/Before.height;
  SetViewport(DocumentMode,Zoom*Factor,Follow);
  const After=Video.getBoundingClientRect();
  Viewport.scrollBy(After.left+U*After.width-CenterX,After.top+V*After.height-CenterY);
}
function FollowPoint(X,Y) {
  if (!Follow) return;
  const Bounds=Viewport.getBoundingClientRect(), Frame=Video.getBoundingClientRect();
  const Px=Frame.left+X*Frame.width/65535, Py=Frame.top+Y*Frame.height/65535;
  if (Px<Bounds.left+24 || Px>Bounds.right-24 || Py<Bounds.top+24 || Py>Bounds.bottom-24)
    Viewport.scrollBy(Px-Bounds.left-Bounds.width/2,Py-Bounds.top-Bounds.height/2);
}
new ResizeObserver(LayoutVideo).observe(Viewport);
Video.addEventListener('resize',LayoutVideo);
window.SetViewport=SetViewport;

