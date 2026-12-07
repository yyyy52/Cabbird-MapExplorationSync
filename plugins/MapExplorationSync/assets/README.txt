apmap-points.tsv
================

Generated from APbetterMap-assets-v1.7.7.zip -> maps/poi/*.js.
POI sourceVersion: CN-PC-3217420.

Columns (UTF-8, tab separated):
region  sceneId  worldAreaId  gameMapId  APbetterMapPointId  markerType  category  displayName  x  y  z  primary  playableId

primary=1 points are queried directly by game Map ID.
primary=0 宝箱 rows are child chest coordinates, matched against loaded
WorldInteractObject positions.  primary=0 rows from other playable child
categories (拍照点/解谜/乌咪) share the parent playable completion and are
grouped with that parent.

Regenerate after an APbetterMap asset update:

    python tools/build_apmap_index.py --poi-dir path/to/maps/poi \
        --out assets/apmap-points.tsv
