"""Prepare pinned NeMo 0.2.0 sources; Python is only a build tool."""
from pathlib import Path
import shutil, subprocess, re, json, hashlib
root = Path(__file__).resolve().parents[1]
research = root.parent / 'research'
src = research / 'NVIDIA-NeMo-Speech.cpp-47f4376'
dst = root / 'third_party/nemo'
dst.mkdir(exist_ok=True)
for name in ('src', 'include'):
    shutil.copytree(src/name, dst/name, dirs_exist_ok=True)
for name in ('LICENSE', 'THIRD_PARTY_NOTICES.md'):
    if (src/name).exists(): shutil.copy2(src/name, dst/name)
p = dst / 'include/nemo_speech/asr.h'
s = p.read_text(encoding='utf-8')
s = s.replace('#if defined(_WIN32)', '#if defined(NEMO_SPEECH_STATIC)\n#define NEMO_SPEECH_ASR_API\n#elif defined(_WIN32)', 1)
p.write_text(s, encoding='utf-8')

# C ABI word-offset requests must also apply to interim results. Preserve late
# native punctuation so a client can revise the previous finalized utterance.
p = dst/'src/asr/c_api.cpp'
s = p.read_text(encoding='utf-8')
mark = 'h->impl = recognizer->impl->streaming_recognize(to_options(options), lang_of(options));'
assert mark in s
s = s.replace(mark, mark+'\n        h->impl->set_interim_words(options && options->enable_word_time_offsets);')
s = s.replace('cfg.backend.gpu = b->gpu;', 'cfg.backend.gpu = b->gpu;\n        cfg.backend.threads = b->threads;')
p.write_text(s, encoding='utf-8')
p = dst/'include/nemo_speech/asr.h'
s = p.read_text(encoding='utf-8')
s = s.replace('int32_t gpu;  // -1 = CPU', 'int32_t gpu;  // -1 = CPU\n    int32_t threads;')
mark = 'NEMO_SPEECH_ASR_API void nemo_speech_asr_result_destroy'
s = s.replace(mark, 'NEMO_SPEECH_ASR_API const char* nemo_speech_asr_result_late_punctuation(const nemo_speech_asr_result*);\n'+mark)
p.write_text(s, encoding='utf-8')
p = dst/'src/asr/c_api.cpp'
s = p.read_text(encoding='utf-8')
s += '\nextern "C" const char* nemo_speech_asr_result_late_punctuation(const nemo_speech_asr_result* r) { return r ? r->value.late_punctuation.c_str() : ""; }\n'
p.write_text(s, encoding='utf-8')

# The wrapper publishes delta activity and owns its retention. Discard old raw
# frames without storing an ever-growing second copy of all past segments.
p=dst/'src/asr/diar/diar_pipeline.h'
s=p.read_text(encoding='utf-8').replace('int64_t stable_frames() const;', '''int64_t stable_frames() const;
    void discard_before(int64_t frame) {
        if (frame <= probs_base_ || frame > stable_frames()) return;
        probs_.erase(probs_.begin(), probs_.begin() + (frame - probs_base_) * n_spk_);
        probs_base_ = frame;
        frozen_segs_.clear();
    }''')
p.write_text(s,encoding='utf-8')
p=dst/'src/asr/diar/diarizer.h'
s=p.read_text(encoding='utf-8').replace('int64_t frame_count() const;', 'int64_t frame_count() const;\n    void discard_before(int64_t frame) { stream_->discard_before(frame); }')
p.write_text(s,encoding='utf-8')
p=dst/'include/nemo_speech/diar.h'
s=p.read_text(encoding='utf-8').replace('#ifdef __cplusplus\n}  // extern', 'NEMO_SPEECH_ASR_API void nemo_speech_diar_discard_before(nemo_speech_diar_stream*, int64_t);\n#ifdef __cplusplus\n}  // extern')
p.write_text(s,encoding='utf-8')
p=dst/'src/asr/c_api.cpp'
s=p.read_text(encoding='utf-8')+'\nextern "C" void nemo_speech_diar_discard_before(nemo_speech_diar_stream* s, int64_t f) { if(s && s->impl) s->impl->discard_before(f); }\n'
p.write_text(s,encoding='utf-8')

# Preserve actual CJK token emission times, never invent within-token times.
p = dst / 'src/asr/decoders/rnnt_greedy_decoder.cpp'
s = p.read_text(encoding='utf-8')
helper = '''
bool contains_cjk(const std::string& text) {
    for (size_t i = 0; i < text.size();) {
        const auto c = static_cast<unsigned char>(text[i++]);
        uint32_t cp = c; int n = 0;
        if ((c & 0xe0) == 0xc0) { cp = c & 0x1f; n = 1; }
        else if ((c & 0xf0) == 0xe0) { cp = c & 0x0f; n = 2; }
        else if ((c & 0xf8) == 0xf0) { cp = c & 7; n = 3; }
        for (int j = 0; j < n && i < text.size(); ++j)
            cp = (cp << 6) | (static_cast<unsigned char>(text[i++]) & 0x3f);
        if ((cp >= 0x3400 && cp <= 0x9fff) || (cp >= 0x20000 && cp <= 0x323af) ||
            (cp >= 0x3040 && cp <= 0x30ff) || (cp >= 0xac00 && cp <= 0xd7af) ||
            (cp >= 0x1100 && cp <= 0x11ff) || (cp >= 0xf900 && cp <= 0xfaff)) return true;
    }
    return false;
}
'''
s = s.replace('class DecodeStepScope {', helper + '\nclass DecodeStepScope {', 1)
old = 'sp_starts_new_word(piece) || pending_word_boundary_'
assert old in s
s = s.replace(old, old + ' || contains_cjk(text) || contains_cjk(cur_.word)', 1)
p.write_text(s, encoding='utf-8')

# Delta getter prevents repeated copies of the whole diarization history.
p = dst / 'include/nemo_speech/diar.h'
s = p.read_text(encoding='utf-8')
decl = '''
NEMO_SPEECH_ASR_API nemo_speech_asr_status nemo_speech_diar_frame_probs_range(
    const nemo_speech_diar_stream*, int64_t first, int64_t count, float* out, size_t capacity);
'''
s = s.replace('#ifdef __cplusplus\n}  // extern', decl + '\n#ifdef __cplusplus\n}  // extern')
p.write_text(s, encoding='utf-8')
p = dst / 'src/asr/c_api.cpp'
s = p.read_text(encoding='utf-8')
impl = '''
nemo_speech_asr_status nemo_speech_diar_frame_probs_range(
    const nemo_speech_diar_stream* stream, int64_t first, int64_t count, float* out, size_t capacity) {
    return guard([&] {
        if (!stream || !out || first < 0 || count < 0) throw std::invalid_argument("invalid frame range");
        const auto v = diar_view(stream);
        if (first < v.base || first > v.n_frames || count > v.n_frames - first ||
            static_cast<uint64_t>(count) > capacity / v.n_spk) throw std::invalid_argument("frame range unavailable");
        std::memcpy(out, v.probs + (first - v.base) * v.n_spk, static_cast<size_t>(count) * v.n_spk * sizeof(float));
        return NEMO_SPEECH_ASR_OK;
    });
}

'''
mark = 'nemo_speech_asr_status\nnemo_speech_diar_segments('
assert mark in s
s = s.replace(mark, impl + mark)
p.write_text(s, encoding='utf-8')

sdk = research/'nemo-speech-0.2.0-vulkan/nemo-speech-0.2.0-windows-x86_64-vulkan'
msvc = Path('D:/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.51.36231/bin/Hostx64/x64')
libdir = root/'third_party/ggml/lib'
bindir = root/'third_party/ggml/bin'
libdir.mkdir(parents=True, exist_ok=True); bindir.mkdir(parents=True, exist_ok=True)
hashes = {}
for name in ('ggml', 'ggml-base', 'ggml-cpu', 'ggml-vulkan'):
    dll = sdk/'bin'/f'{name}.dll'
    output = subprocess.check_output([str(msvc/'dumpbin.exe'), '/exports', str(dll)], text=True)
    exports = re.findall(r'^\s+\d+\s+[0-9A-F]+\s+[0-9A-F]+\s+(\S+)', output, re.M)
    assert exports, name
    deffile = libdir/f'{name}.def'
    deffile.write_text(f'LIBRARY {name}\nEXPORTS\n' + '\n'.join(exports) + '\n')
    subprocess.run([str(msvc/'lib.exe'), '/nologo', '/machine:x64', f'/def:{deffile}', f'/out:{libdir/name}.lib'], check=True)
    shutil.copy2(dll, bindir/dll.name)
    hashes[dll.name] = hashlib.sha256(dll.read_bytes()).hexdigest()
shutil.copytree(sdk/'share/licenses', root/'third_party/licenses', dirs_exist_ok=True)
(root/'third_party/ggml/hashes.json').write_text(json.dumps(hashes, indent=2))
print('Prepared sources, timing/range patches and backend import archives.')
