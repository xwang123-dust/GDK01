#!/usr/bin/env python3
"""
Build the SPIFFS assets partition.

Default usage:
    python3 ./build.py

Behavior:
1. Read JPG animation sources from components/xiaozhi-fonts/png/twemoji_32
2. Generate a human-editable JPG patch manifest template if it doesn't exist
3. Package the manifest and staged assets into assets.bin
"""

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path


SCRIPT_DIR = Path(__file__).resolve().parent
PROJECT_ROOT = SCRIPT_DIR.parent.parent
DEFAULT_WAKE_MODEL = PROJECT_ROOT / "managed_components/espressif__esp-sr/model/wakenet_model/wn9_nihaoxiaozhi_tts"
DEFAULT_EMOJI_ROOT = PROJECT_ROOT / "components/xiaozhi-fonts/png/twemoji_32"
DEFAULT_PATCH_MANIFEST = DEFAULT_EMOJI_ROOT / "jpg_patch_manifest.json"

PLACEHOLDER_COORD = -1
PLACEHOLDER_SIZE = -1
DEFAULT_FPS = 15


def ensure_dir(directory: Path):
    directory.mkdir(parents=True, exist_ok=True)


def copy_file(src: Path, dst: Path):
    if not src.exists():
        print(f"Warning: source file does not exist: {src}")
        return False
    ensure_dir(dst.parent)
    shutil.copy2(src, dst)
    print(f"Copied: {src} -> {dst}")
    return True


def copy_directory(src: Path, dst: Path):
    if not src.exists():
        print(f"Warning: source directory does not exist: {src}")
        return False
    shutil.copytree(src, dst, dirs_exist_ok=True)
    print(f"Copied directory: {src} -> {dst}")
    return True


def natural_sort_key(path: Path):
    parts = re.split(r"(\d+)", path.stem)
    key = []
    for part in parts:
        if part.isdigit():
            key.append(int(part))
        else:
            key.append(part.lower())
    return key


def parse_jpeg_size(path: Path):
    with path.open("rb") as f:
        data = f.read(2)
        if data != b"\xff\xd8":
            raise ValueError(f"{path} is not a JPEG file")

        while True:
            marker_prefix = f.read(1)
            if not marker_prefix:
                break
            if marker_prefix != b"\xff":
                continue

            marker = f.read(1)
            while marker == b"\xff":
                marker = f.read(1)
            if not marker:
                break

            marker_value = marker[0]
            if marker_value in (0xD8, 0xD9):
                continue

            length_bytes = f.read(2)
            if len(length_bytes) != 2:
                break
            segment_length = int.from_bytes(length_bytes, "big")
            if segment_length < 2:
                raise ValueError(f"Invalid JPEG segment in {path}")

            if marker_value in {
                0xC0, 0xC1, 0xC2, 0xC3, 0xC5, 0xC6, 0xC7,
                0xC9, 0xCA, 0xCB, 0xCD, 0xCE, 0xCF,
            }:
                segment = f.read(segment_length - 2)
                if len(segment) < 5:
                    break
                height = int.from_bytes(segment[1:3], "big")
                width = int.from_bytes(segment[3:5], "big")
                return width, height

            f.seek(segment_length - 2, os.SEEK_CUR)

    raise ValueError(f"Could not parse JPEG size from {path}")


def derive_animation_name(directory: Path, jpg_files):
    stripped_stems = []
    for path in jpg_files:
        stem = path.stem.strip()
        if stem.lower() in {"weizhi", "below"}:
            continue
        stripped = re.sub(r"_(\d+|below)\s*$", "", stem, flags=re.IGNORECASE)
        if stripped:
            stripped_stems.append(stripped)

    majority_name = None
    if stripped_stems:
        counts = {}
        for stem in stripped_stems:
            counts[stem] = counts.get(stem, 0) + 1
        majority_name = max(counts.items(), key=lambda item: (item[1], len(item[0])))[0]

    below_candidates = sorted([p for p in jpg_files if "below" in p.stem.lower()], key=natural_sort_key)
    if below_candidates:
        below_stem = below_candidates[0].stem.strip()
        below_name = re.sub(r"_below\s*$", "", below_stem, flags=re.IGNORECASE).strip()
        if below_name:
            if re.fullmatch(r"e\d+(_(left|right))?", below_name, flags=re.IGNORECASE) and majority_name:
                return majority_name
            return below_name

    if majority_name:
        return majority_name
    return directory.name


def select_first_frame(jpg_files, animation_name):
    below_candidates = []
    candidates = []
    for path in jpg_files:
        stem = path.stem.strip()
        if stem.lower() == "weizhi":
            continue
        if "below" in stem.lower():
            below_candidates.append(path)
        width, height = parse_jpeg_size(path)
        candidates.append((path, width * height, 1 if re.search(r"_0+$", stem) else 0))

    if below_candidates:
        below_candidates.sort(key=natural_sort_key)
        return below_candidates[0]

    if not candidates:
        return None
    candidates.sort(key=lambda item: (-item[1], -item[2], natural_sort_key(item[0])))
    return candidates[0][0]


def discover_patch_animation_directories(emoji_root: Path):
    directories = []
    if not emoji_root.exists():
        return directories

    for child in sorted(emoji_root.iterdir()):
        if not child.is_dir():
            continue
        jpg_files = sorted([p for p in child.iterdir() if p.suffix.lower() == ".jpg"], key=natural_sort_key)
        if jpg_files:
            directories.append((child, jpg_files))
    return directories


def load_existing_manifest_animation_map(manifest_path: Path):
    if not manifest_path.exists():
        return {}

    try:
        with manifest_path.open("r", encoding="utf-8") as f:
            manifest = json.load(f)
    except (OSError, json.JSONDecodeError) as e:
        print(f"Warning: failed to parse existing manifest {manifest_path}: {e}")
        return {}

    animation_map = {}
    for animation in manifest.get("animations", []):
        if not isinstance(animation, dict):
            continue
        name = animation.get("name")
        if isinstance(name, str) and name:
            animation_map[name] = animation
    return animation_map


def extract_saved_patch_xy(animation):
    patch = animation.get("patch")
    if isinstance(patch, dict):
        x = patch.get("x")
        y = patch.get("y")
        if isinstance(x, int) and isinstance(y, int):
            return x, y

    frames = normalize_animation_frames(animation)
    if not frames:
        return None, None

    first_frame = frames[0]
    if not isinstance(first_frame, dict):
        return None, None

    patches = first_frame.get("patches", [])
    if not patches or not isinstance(patches[0], dict):
        return None, None

    x = patches[0].get("x")
    y = patches[0].get("y")
    if isinstance(x, int) and isinstance(y, int):
        return x, y

    return None, None


def generate_patch_manifest_template(emoji_root: Path, manifest_path: Path):
    animations = []
    existing_animation_map = load_existing_manifest_animation_map(manifest_path)

    for directory, jpg_files in discover_patch_animation_directories(emoji_root):
        animation_name = derive_animation_name(directory, jpg_files)
        first_frame = select_first_frame(jpg_files, animation_name)
        if first_frame is None:
            print(f"Skip directory without valid first frame: {directory}")
            continue

        first_width, first_height = parse_jpeg_size(first_frame)
        frame_sources = []
        patch_width = None
        patch_height = None
        patch_size_mismatch = False

        for path in jpg_files:
            if path == first_frame:
                continue

            stem = path.stem.strip()
            if stem.lower() == "weizhi":
                continue

            current_patch_width, current_patch_height = parse_jpeg_size(path)
            if patch_width is None:
                patch_width = current_patch_width
                patch_height = current_patch_height
            elif patch_width != current_patch_width or patch_height != current_patch_height:
                patch_size_mismatch = True
            frame_sources.append(str(path.relative_to(emoji_root)).replace("\\", "/"))

        animation_entry = {
            "name": animation_name,
            "canvas_width": first_width,
            "canvas_height": first_height,
            "fps": DEFAULT_FPS,
            "loop_count": 0,
            "first_frame": {
                "source": str(first_frame.relative_to(emoji_root)).replace("\\", "/"),
                "detected_width": first_width,
                "detected_height": first_height,
            },
            "frames": frame_sources,
        }

        if frame_sources:
            patch_x = PLACEHOLDER_COORD
            patch_y = PLACEHOLDER_COORD
            patch_width_value = patch_width if patch_width is not None else PLACEHOLDER_SIZE
            patch_height_value = patch_height if patch_height is not None else PLACEHOLDER_SIZE
            if patch_width == first_width:
                patch_x = 0
            if patch_height == first_height:
                patch_y = 0

            previous_animation = existing_animation_map.get(animation_name)
            if previous_animation is not None:
                saved_x, saved_y = extract_saved_patch_xy(previous_animation)
                if saved_x is not None:
                    patch_x = saved_x
                if saved_y is not None:
                    patch_y = saved_y

            animation_entry["patch"] = {
                "x": patch_x,
                "y": patch_y,
                "width": patch_width_value,
                "height": patch_height_value,
                "detected_width": patch_width,
                "detected_height": patch_height,
            }
            if patch_size_mismatch:
                animation_entry["patch"]["warning"] = "detected_patch_size_mismatch"

        animations.append(animation_entry)

    manifest = {
        "version": 1,
        "description": "Template manifest for JPG patch animations. The first frame is full image. Subsequent frames share one fixed patch rect. Please update patch x/y/width/height manually.",
        "placeholder_coord": PLACEHOLDER_COORD,
        "placeholder_size": PLACEHOLDER_SIZE,
        "source_root": str(emoji_root.relative_to(PROJECT_ROOT)).replace("\\", "/"),
        "animations": animations,
    }

    ensure_dir(manifest_path.parent)
    with manifest_path.open("w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=4, ensure_ascii=False)
    print(f"Generated JPG patch manifest template: {manifest_path}")


def stage_asset(src_path: Path, assets_dir: Path, counter_holder, prefix: str):
    counter_holder[0] += 1
    staged_name = f"{prefix}_{counter_holder[0]:04d}{src_path.suffix.lower()}"
    staged_path = assets_dir / staged_name
    copy_file(src_path, staged_path)
    return staged_name


def load_patch_manifest(manifest_path: Path):
    with manifest_path.open("r", encoding="utf-8") as f:
        return json.load(f)


def normalize_animation_frames(animation):
    frames = animation.get("frames", [])
    patch = animation.get("patch")

    if frames and isinstance(frames[0], str):
        normalized = []
        for source in frames:
            normalized.append({
                "patches": [{
                    "source": source,
                    "x": patch.get("x", PLACEHOLDER_COORD) if patch else PLACEHOLDER_COORD,
                    "y": patch.get("y", PLACEHOLDER_COORD) if patch else PLACEHOLDER_COORD,
                    "width": patch.get("width", PLACEHOLDER_SIZE) if patch else PLACEHOLDER_SIZE,
                    "height": patch.get("height", PLACEHOLDER_SIZE) if patch else PLACEHOLDER_SIZE,
                    "detected_width": patch.get("detected_width", 0) if patch else 0,
                    "detected_height": patch.get("detected_height", 0) if patch else 0,
                }]
            })
        return normalized

    return frames


def package_patch_manifest(manifest_data, emoji_root: Path, assets_dir: Path):
    packaged = {
        "version": manifest_data.get("version", 1),
        "animations": [],
    }
    asset_counter = [0]

    for animation in manifest_data.get("animations", []):
        first_frame = animation.get("first_frame", {})
        first_source = first_frame.get("source")
        if not first_source:
            print(f"Skip animation without first_frame.source: {animation.get('name', '<unnamed>')}")
            continue

        first_source_path = emoji_root / first_source
        if not first_source_path.exists():
            print(f"Warning: missing first frame source: {first_source_path}")
            continue

        packaged_animation = {
            "name": animation.get("name", first_source_path.stem),
            "canvas_width": animation.get("canvas_width", 0),
            "canvas_height": animation.get("canvas_height", 0),
            "fps": animation.get("fps", DEFAULT_FPS),
            "loop_count": animation.get("loop_count", 0),
            "first_frame": {
                "file": stage_asset(first_source_path, assets_dir, asset_counter, "jpgf"),
                "source": first_source,
            },
            "frames": [],
        }

        if "patch" in animation:
            packaged_animation["patch"] = {
                "x": animation["patch"].get("x", PLACEHOLDER_COORD),
                "y": animation["patch"].get("y", PLACEHOLDER_COORD),
                "width": animation["patch"].get("width", PLACEHOLDER_SIZE),
                "height": animation["patch"].get("height", PLACEHOLDER_SIZE),
                "detected_width": animation["patch"].get("detected_width", 0),
                "detected_height": animation["patch"].get("detected_height", 0),
            }
            if "warning" in animation["patch"]:
                packaged_animation["patch"]["warning"] = animation["patch"]["warning"]

        for frame in normalize_animation_frames(animation):
            packaged_patches = []
            for patch in frame.get("patches", []):
                patch_source = patch.get("source")
                if not patch_source:
                    continue
                patch_source_path = emoji_root / patch_source
                if not patch_source_path.exists():
                    print(f"Warning: missing patch source: {patch_source_path}")
                    continue
                packaged_patches.append({
                    "file": stage_asset(patch_source_path, assets_dir, asset_counter, "jpgp"),
                    "source": patch_source,
                    "x": patch.get("x", PLACEHOLDER_COORD),
                    "y": patch.get("y", PLACEHOLDER_COORD),
                    "width": patch.get("width", PLACEHOLDER_SIZE),
                    "height": patch.get("height", PLACEHOLDER_SIZE),
                    "detected_width": patch.get("detected_width", 0),
                    "detected_height": patch.get("detected_height", 0),
                })
            if packaged_patches:
                packaged_animation["frames"].append({"patches": packaged_patches})

        packaged["animations"].append(packaged_animation)

    manifest_filename = "jpg_patch_manifest.json"
    manifest_output = assets_dir / manifest_filename
    with manifest_output.open("w", encoding="utf-8") as f:
        json.dump(packaged, f, indent=4, ensure_ascii=False)
    print(f"Generated packaged JPG patch manifest: {manifest_output}")
    return manifest_filename, packaged


def process_wakenet_model(wakenet_model_dir: Path, build_dir: Path, assets_dir: Path):
    if not wakenet_model_dir or not wakenet_model_dir.exists():
        return None

    wakenet_build_dir = build_dir / "wakenet_model"
    if wakenet_build_dir.exists():
        shutil.rmtree(wakenet_build_dir)

    copy_directory(wakenet_model_dir, wakenet_build_dir / wakenet_model_dir.name)
    srmodels_output = wakenet_build_dir / "srmodels.bin"
    try:
        subprocess.run(
            [sys.executable, "pack_model.py", "-m", str(wakenet_build_dir), "-o", "srmodels.bin"],
            check=True,
            cwd=SCRIPT_DIR,
        )
        copy_file(srmodels_output, assets_dir / "srmodels.bin")
        return "srmodels.bin"
    except subprocess.CalledProcessError as e:
        print(f"Error: failed to generate srmodels.bin: {e}")
        return None


def process_text_font(text_font_file: Path, assets_dir: Path):
    if not text_font_file or not text_font_file.exists():
        if text_font_file:
            print(f"Warning: text font file not found: {text_font_file}")
        return None

    font_filename = text_font_file.name
    copy_file(text_font_file, assets_dir / font_filename)
    return font_filename


def process_root_png_emoji_collection(emoji_root: Path, assets_dir: Path):
    emoji_list = []
    for path in sorted(emoji_root.iterdir()):
        if not path.is_file() or path.suffix.lower() != ".png":
            continue
        if copy_file(path, assets_dir / path.name):
            emoji_list.append({
                "name": path.stem,
                "file": path.name,
                "type": "png",
            })
    return emoji_list


def generate_index_json(assets_dir: Path, srmodels, text_font, emoji_collection, jpg_patch_manifest_file):
    index_data = {"version": 1}
    if srmodels:
        index_data["srmodels"] = srmodels
    if text_font:
        index_data["text_font"] = text_font
    if emoji_collection:
        index_data["emoji_collection"] = emoji_collection
    if jpg_patch_manifest_file:
        index_data["jpg_patch_manifest"] = jpg_patch_manifest_file

    index_path = assets_dir / "index.json"
    with index_path.open("w", encoding="utf-8") as f:
        json.dump(index_data, f, indent=4, ensure_ascii=False)
    print(f"Generated: {index_path}")


def generate_config_json(build_dir: Path):
    config_data = {
        "include_path": str((SCRIPT_DIR / "build/include").resolve()),
        "assets_path": str((SCRIPT_DIR / "build/assets").resolve()),
        "image_file": str((SCRIPT_DIR / "build/output/assets.bin").resolve()),
        "lvgl_ver": "9.3.0",
        "assets_size": "0x400000",
        "support_format": ".png, .jpg, .bin, .json",
        "name_length": "32",
        "split_height": "0",
        "support_qoi": False,
        "support_spng": False,
        "support_sjpg": False,
        "support_sqoi": False,
        "support_raw": False,
        "support_raw_dither": False,
        "support_raw_bgr": False,
        "support_avi": False,
    }

    config_path = build_dir / "config.json"
    with config_path.open("w", encoding="utf-8") as f:
        json.dump(config_data, f, indent=4, ensure_ascii=False)
    print(f"Generated: {config_path}")
    return config_path


def resolve_existing_text_font(user_value: str):
    if not user_value:
        return None
    candidate = Path(user_value)
    if not candidate.is_absolute():
        candidate = (PROJECT_ROOT / user_value).resolve()
    return candidate


def main():
    parser = argparse.ArgumentParser(description="Build the SPIFFS assets partition for JPG patch animations")
    parser.add_argument("--wakenet_model", default=str(DEFAULT_WAKE_MODEL), help="Path to wakenet model directory")
    parser.add_argument("--text_font", default="", help="Path to text font file")
    parser.add_argument("--emoji_root", default=str(DEFAULT_EMOJI_ROOT), help="Path to twemoji_32 source directory")
    parser.add_argument("--patch_manifest", default=str(DEFAULT_PATCH_MANIFEST), help="Path to editable JPG patch manifest")
    parser.add_argument("--force_regen_manifest", action="store_true", help="Regenerate manifest template even if it exists")
    args = parser.parse_args()

    build_dir = SCRIPT_DIR / "build"
    assets_dir = build_dir / "assets"
    if assets_dir.exists():
        shutil.rmtree(assets_dir)
    ensure_dir(build_dir)
    ensure_dir(assets_dir)

    emoji_root = Path(args.emoji_root).resolve()
    patch_manifest_path = Path(args.patch_manifest).resolve()
    if not emoji_root.exists():
        print(f"Error: emoji root does not exist: {emoji_root}")
        sys.exit(1)

    if args.force_regen_manifest or not patch_manifest_path.exists():
        generate_patch_manifest_template(emoji_root, patch_manifest_path)
    else:
        print(f"Using existing JPG patch manifest: {patch_manifest_path}")

    patch_manifest_data = load_patch_manifest(patch_manifest_path)

    print("Starting to build SPIFFS assets partition (JPG patch mode)...")
    wakenet_model_path = Path(args.wakenet_model).resolve() if args.wakenet_model else None
    text_font_path = resolve_existing_text_font(args.text_font)

    srmodels = process_wakenet_model(wakenet_model_path, build_dir, assets_dir)
    text_font = process_text_font(text_font_path, assets_dir)
    emoji_collection = process_root_png_emoji_collection(emoji_root, assets_dir)
    jpg_patch_manifest_file, _ = package_patch_manifest(patch_manifest_data, emoji_root, assets_dir)

    generate_index_json(assets_dir, srmodels, text_font, emoji_collection, jpg_patch_manifest_file)
    config_path = generate_config_json(build_dir)

    try:
        subprocess.run(
            [sys.executable, "spiffs_assets_gen.py", "--config", str(config_path)],
            check=True,
            cwd=SCRIPT_DIR,
        )
        print("Successfully packaged assets.bin")
    except subprocess.CalledProcessError as e:
        print(f"Error: failed to package assets.bin: {e}")
        sys.exit(1)

    shutil.copy(build_dir / "output" / "assets.bin", build_dir / "assets.bin")
    target_main_dir = PROJECT_ROOT / "main"
    ensure_dir(target_main_dir)
    shutil.copy2(build_dir / "assets.bin", target_main_dir / "assets.bin")
    print(f"Copied assets.bin to {target_main_dir / 'assets.bin'}")
    print(f"Editable manifest path: {patch_manifest_path}")


if __name__ == "__main__":
    main()
