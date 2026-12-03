# PointCloudClassification

Classify every point of an aerial LiDAR cloud with a GeoKernel AI model and compare the result
with the provider's own classes in the 3D viewer.

![PointCloudClassification](Screenshot.png)

## What it shows

- `AiPointCloudClassifier::classifyFile` labels every point of a LAS/LAZ file, window by window
  (50 m windows every 25 m), on the CPU or CUDA (falls back to the CPU), with progress and cancel.
  The result is written as a new LAS file with the AI classes in the classification field; the
  input file is not changed.
- The model's classes: other (1), ground (2), vegetation (5), building (6), water (9), bridge (17)
  and permanent structure (64).
- The table lists the points of each AI class and, because the sample already carries the
  provider's classes, the reference points and IoU per class (`AiPointCloudFileClassification::evaluation`:
  provider codes 3/4/5 count as vegetation, 1 as other). The summary gives the overall agreement and
  the mean IoU over the classes the source contains.
- Display: AI classes, source classes (swisstopo), height or intensity. The preview shows 250,000
  evenly sampled points, the same points for the AI and the source classes, so the two can be
  compared point for point.

## Data and model

At first launch two archives are downloaded next to the executable (`data/`), checked against the
SHA-256 values in `sample-assets.json` / `model-assets.json`, extracted, and every file is checked
again before use. Later launches reuse the verified files.

- Sample: `zurich_pointcloud_classification_v1.zip` (6.4 MB), a 300 x 300 m crop of swisstopo
  swissSURFACE3D tile 2677-1251 (2018), 1,476,009 points, LAS 1.2 point format 1 (intensity, returns,
  the provider's classes; no RGB), LV95 / LN02. Free geodata of swisstopo; attribution required
  (see `ATTRIBUTION.txt` in the archive).
- Model: `geokernel-fractal-pointcloud-7cl-onnx-v1.zip` (`geokernel.pointcloud-classifier/1` package
  with `MODEL_CARD.md`), trained by GeoKernel on IGN FRACTAL (Etalab Open Licence 2.0).

Offline, pass local copies of the two archives:

```
PointCloudClassification.exe --sample-archive <zurich_pointcloud_classification_v1.zip> --model-archive <geokernel-fractal-pointcloud-7cl-onnx-v1.zip>
```

## Build

Requires Qt 6, Vulkan and GeoKernel **1.5.41 or newer**. Configure downloads the latest published
SDK and verifies the release SHA-256 manifest. An explicit `-DGEOKERNEL_ROOT=<sdk>` permits a local
development SDK.

```
cmake --preset windows-msvc -DCMAKE_PREFIX_PATH=<Qt>/msvc2022_64
cmake --build build/windows-msvc --config Release
```

Output: `outputs/windows/Release/bin/PointCloudClassification.exe`.

Controls: left drag pans, wheel/right drag zooms, middle/Ctrl+left drag orbits, Shift+left drag looks.
