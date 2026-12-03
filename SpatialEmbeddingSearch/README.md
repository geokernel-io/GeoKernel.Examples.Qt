# Spatial embedding search — places that look alike, in one CRS, area and time span

Search the AlphaEarth embeddings of the Netherlands for places that look like a seed place: a solar
park, greenhouses, a forest, a town centre. Each search is limited to one CRS, one extent and a range
of years, and the panel shows how many records each filter rejected.

```
AlphaEarth embeddings, Netherlands, 2018 / 2021 / 2024, 1 km, UTM zones 31N and 32N (GeoKernel.SampleData)
  ─► SpatialEmbeddingIndex (HNSW): 227 424 records, each with its extent, CRS and year
  ─► query: a seed cell's embedding + CRS + extent + years ─► matches + what each filter rejected
```

The Qt version uses `GeoKernel::Core::Semantic::SpatialEmbeddingIndex` directly and draws the
matching 1 km cells in their own UTM zone; the viewer projects them onto the RD New map. All
application C++ is in `main.cpp`; asset download is in `ModelDownload.h`.

![Spatial embedding search](Screenshot.png)

## Build and run

From an x64 Visual Studio developer terminal:

```bat
cd /d D:\projects\GeoKernel.Examples.Qt\SpatialEmbeddingSearch
cmake --preset windows-msvc -DCMAKE_MAKE_PROGRAM=C:/Ninja/ninja.exe -DCMAKE_PREFIX_PATH=C:/Qt/6.11.0/msvc2022_64
cmake --build --preset windows-msvc-release
outputs\windows\Release\bin\SpatialEmbeddingSearch.exe
```

Requires Qt 6 and GeoKernel **1.5.41 or newer**. Configure downloads the latest published SDK
and verifies the release SHA-256 manifest. An explicit `-DGEOKERNEL_ROOT=<sdk>` permits a local
development SDK.

`SpatialEmbeddingSearch.exe --screenshot out.png` runs the three searches below, saves the window and
a summary (`out.png.txt`), and exits with 0 when every match passed the filters. This README's
screenshot was made that way.

## What the filters do

Every record keeps its own extent, CRS and year, and a query states all three. The index walks its
HNSW graph by similarity and keeps only the records that pass the filters. It counts the ones each
filter rejected, and a result never contains a record that fails a filter.

- **CRS.** A query in EPSG:32631 only sees records in EPSG:32631, so extents are always compared in
  the same coordinate system.
- **Cross-zone search.** A seed cell from one zone can be searched in the other: its embedding is
  compared, its extent never is.
- **Extent.** Records outside the query extent (in the query's CRS) are rejected.
- **Time.** Records whose year lies outside the query years are rejected.

The `--screenshot` run (`--smoke` on the other platforms) makes three searches that each show one filter. It checks that every match passes
all three filters, and gives the same numbers on every platform:

| Search | Matches (best similarity) | Rejected by CRS / extent / time |
|---|---|---|
| Solar park 2024, zone 31, 2018 only | 20 (0.925) | 495 / 0 / 1 006 |
| Greenhouses 2024, zone 31, Randstad, all years | 20 (1.000) | 52 / 175 / 0 |
| Solar park 2024 (zone 31), searched in zone 32, Groningen and Drenthe, 2024 | 20 (0.961) | 3 773 / 392 / 721 |

Building the index takes about 10–30 s depending on the platform; each query takes 1–5 ms.

## Workflow

1. **Look for places like:** pick a seed place, for example the Zuyderzon solar park in Almere,
   Westland greenhouses, the Veluwe forest, Amsterdam centre, the Markermeer or Groningen farmland.
2. **Seed year:** the year of the seed cell's embedding.
3. **Search in:** the CRS and the extent: one zone as a whole, or a region such as Randstad,
   Flevoland, Groningen and Drenthe, or Twente and Achterhoek.
4. **Years:** the time filter, a single year or a range.
5. **Search.** The panel shows the matches and how many records the CRS, extent and time filters
   rejected. On the map:
   - the matches are red;
   - the seed is blue;
   - the query extent is yellow, drawn in its UTM zone and projected onto the RD New map;
   - the preview of the last year of the range is the background.

## Credits

The AlphaEarth Foundations Satellite Embedding dataset is produced by Google and Google DeepMind
(CC BY 4.0). The 2018, 2021 and 2024 layers come from the Source Cooperative mirror, resampled to
1 km by GeoKernel.

## Data

`netherlands_alphaearth_2018_2024_1km_v1.zip` (GeoKernel.SampleData v1, 14 MB, SHA-256 checked and cached
on the first run):

- **Embeddings.** AlphaEarth Foundations annual satellite embeddings for 2018, 2021 and 2024. One 1 km
  grid per year and UTM zone: EPSG:32631 west of 6° E (193 × 319 cells) and EPSG:32632 east of it
  (97 × 317 cells). Each cell has 64 values, stored as signed bytes (×127). There are 227 424 cells
  with data.
- **`embeddings.json`.** The grid layout, six seed places and six query extents. Each extent is given
  in its own CRS, with a WGS84 outline for drawing.
- **`centers.bin`.** The WGS84 centre of every cell, used to draw the matches.
- **`preview_<year>.tif`.** A false-colour picture of each year in RD New (EPSG:28992): the first
  three principal components of the 2024 vectors. Water is green, towns red and forests purple.

The data was built with GeoKernel.Cloud `EmbeddingCollection` from the 640 m overview level of the
Source Cooperative mirror (59 MB read).
