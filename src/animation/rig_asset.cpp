#include "animation/rig_asset.h"

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "assets/io.h"

namespace apex::animation {

namespace {

constexpr u32 kMaxTokens = 48u;
constexpr usize kMaxTokenLength = 96u;

struct Token {
    char text[kMaxTokenLength]{};
};

u32 tokenizeLine(const char *line, Token *out, u32 maxTokens) noexcept
{
    u32 count = 0u;
    const char *p = line;
    while (*p != '\0' && count < maxTokens) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        usize len = 0u;
        if (*p == '"') {
            ++p;
            while (*p != '\0' && *p != '"') {
                if (*p == '\\' && p[1] != '\0') {
                    ++p;
                }
                if (len + 1u < kMaxTokenLength) {
                    out[count].text[len++] = *p;
                }
                ++p;
            }
            if (*p == '"') {
                ++p;
            }
        } else {
            while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
                if (len + 1u < kMaxTokenLength) {
                    out[count].text[len++] = *p;
                }
                ++p;
            }
        }
        out[count].text[len] = '\0';
        ++count;
    }
    return count;
}

bool parseFloat(const char *text, f32 &out) noexcept
{
    if (text == nullptr || text[0] == '\0') {
        return false;
    }
    char *end = nullptr;
    errno = 0;
    const float value = std::strtof(text, &end);
    if (end == text || *end != '\0' || errno == ERANGE || !std::isfinite(value)) {
        return false;
    }
    out = value;
    return true;
}

bool parseI32(const char *text, i32 &out) noexcept
{
    if (text == nullptr || text[0] == '\0') {
        return false;
    }
    char *end = nullptr;
    errno = 0;
    const long value = std::strtol(text, &end, 10);
    if (end == text || *end != '\0' || errno == ERANGE || value < -2147483647L ||
        value > 2147483647L) {
        return false;
    }
    out = static_cast<i32>(value);
    return true;
}

bool parseU32(const char *text, u32 &out) noexcept
{
    i32 value = 0;
    if (!parseI32(text, value) || value < 0) {
        return false;
    }
    out = static_cast<u32>(value);
    return true;
}

void setError(RigError *error, u32 line, const char *message) noexcept
{
    if (error == nullptr) {
        return;
    }
    error->line = line;
    std::snprintf(error->message, sizeof(error->message), "%s",
                  message != nullptr ? message : "");
}

void appendQuoted(std::string &out, const char *text) noexcept
{
    out.push_back('"');
    if (text != nullptr) {
        for (const char *p = text; *p != '\0'; ++p) {
            if (*p == '"' || *p == '\\') {
                out.push_back('\\');
            }
            out.push_back(*p);
        }
    }
    out.push_back('"');
}

const char *pathName(TrackPath path) noexcept
{
    switch (path) {
    case TrackPath::Translation:
        return "pos";
    case TrackPath::Rotation:
        return "rot";
    case TrackPath::Scale:
        return "scale";
    }
    return "pos";
}

const char *interpolationName(Interpolation interpolation) noexcept
{
    switch (interpolation) {
    case Interpolation::Linear:
        return "linear";
    case Interpolation::Step:
        return "step";
    case Interpolation::CubicSpline:
        return "cubic";
    }
    return "linear";
}

u32 trackComponents(TrackPath path) noexcept
{
    return path == TrackPath::Rotation ? 4u : 3u;
}

u32 trackStride(const Track &track) noexcept
{
    return trackComponents(track.path) *
           (track.interpolation == Interpolation::CubicSpline ? 3u : 1u);
}

bool parsePath(const char *text, TrackPath &out) noexcept
{
    if (std::strcmp(text, "pos") == 0 || std::strcmp(text, "translation") == 0) {
        out = TrackPath::Translation;
        return true;
    }
    if (std::strcmp(text, "rot") == 0 || std::strcmp(text, "rotation") == 0) {
        out = TrackPath::Rotation;
        return true;
    }
    if (std::strcmp(text, "scale") == 0) {
        out = TrackPath::Scale;
        return true;
    }
    return false;
}

bool parseInterpolation(const char *text, Interpolation &out) noexcept
{
    if (std::strcmp(text, "linear") == 0) {
        out = Interpolation::Linear;
        return true;
    }
    if (std::strcmp(text, "step") == 0) {
        out = Interpolation::Step;
        return true;
    }
    if (std::strcmp(text, "cubic") == 0) {
        out = Interpolation::CubicSpline;
        return true;
    }
    return false;
}

bool nearF(f32 a, f32 b) noexcept
{
    return std::fabs(a - b) <= 1e-6f;
}

bool sameMat4(const Mat4 &a, const Mat4 &b) noexcept
{
    for (u32 i = 0u; i < 16u; ++i) {
        if (!nearF(a.m[i], b.m[i])) {
            return false;
        }
    }
    return true;
}

bool sameVec3(Vec3 a, Vec3 b) noexcept
{
    return nearF(a.x, b.x) && nearF(a.y, b.y) && nearF(a.z, b.z);
}

bool sameQuat(Quat a, Quat b) noexcept
{
    return nearF(a.x, b.x) && nearF(a.y, b.y) && nearF(a.z, b.z) && nearF(a.w, b.w);
}

bool sameFloats(const std::vector<f32> &a, const std::vector<f32> &b) noexcept
{
    if (a.size() != b.size()) {
        return false;
    }
    for (usize i = 0u; i < a.size(); ++i) {
        if (!nearF(a[i], b[i])) {
            return false;
        }
    }
    return true;
}

} // namespace

bool buildRigFromImported(const ImportedAnimation &imported, RigAsset &out) noexcept
{
    out = RigAsset{};
    if (imported.skeleton.joints.empty()) {
        return false;
    }
    std::snprintf(out.name, sizeof(out.name), "rig");
    out.skeleton = imported.skeleton;
    out.clips = imported.clips;
    for (usize i = 0u; i < out.clips.size(); ++i) {
        StateDef state;
        const char *clipName = out.clips[i].name[0] != '\0' ? out.clips[i].name : "Clip";
        std::snprintf(state.name, sizeof(state.name), "%.31s", clipName);
        state.clip = static_cast<u32>(i);
        state.loop = out.clips[i].loop;
        state.speed = 1.0f;
        out.states.push_back(state);
    }
    if (out.states.size() >= 2u) {
        TransitionDef transition;
        transition.from = 0u;
        transition.to = 1u;
        transition.duration = 0.2f;
        transition.hasExitTime = false;
        transition.exitTime = 0.0f;
        std::snprintf(transition.trigger, sizeof(transition.trigger), "walk");
        out.transitions.push_back(transition);
    }
    out.initialState = 0u;
    return true;
}

bool saveRigAssetText(const RigAsset &rig, std::string &out) noexcept
{
    out.clear();
    out += "apexrig 1\n";
    out += "skeleton ";
    appendQuoted(out, rig.name);
    out.push_back('\n');
    char line[512];
    for (usize i = 0u; i < rig.skeleton.joints.size(); ++i) {
        const Joint &joint = rig.skeleton.joints[i];
        out += "joint ";
        std::snprintf(line, sizeof(line), "%u ", static_cast<unsigned>(i));
        out += line;
        appendQuoted(out, joint.name);
        std::snprintf(line, sizeof(line), " parent %d\n", static_cast<int>(joint.parent));
        out += line;
        std::snprintf(line, sizeof(line),
                      "bind %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g\n",
                      static_cast<double>(joint.bindTranslation.x),
                      static_cast<double>(joint.bindTranslation.y),
                      static_cast<double>(joint.bindTranslation.z),
                      static_cast<double>(joint.bindRotation.x),
                      static_cast<double>(joint.bindRotation.y),
                      static_cast<double>(joint.bindRotation.z),
                      static_cast<double>(joint.bindRotation.w),
                      static_cast<double>(joint.bindScale.x),
                      static_cast<double>(joint.bindScale.y),
                      static_cast<double>(joint.bindScale.z));
        out += line;
        out += "ibm";
        for (u32 m = 0u; m < 16u; ++m) {
            std::snprintf(line, sizeof(line), " %.9g", static_cast<double>(joint.inverseBind.m[m]));
            out += line;
        }
        out.push_back('\n');
    }
    for (const AnimationClip &clip : rig.clips) {
        out += "clip ";
        appendQuoted(out, clip.name);
        std::snprintf(line, sizeof(line), " duration %.9g loop %d\n",
                      static_cast<double>(clip.duration), clip.loop ? 1 : 0);
        out += line;
        for (const Track &track : clip.tracks) {
            std::snprintf(line, sizeof(line), "track %u %s %s %u\n",
                          static_cast<unsigned>(track.joint), pathName(track.path),
                          interpolationName(track.interpolation),
                          static_cast<unsigned>(track.times.size()));
            out += line;
            const u32 stride = trackStride(track);
            for (usize k = 0u; k < track.times.size(); ++k) {
                std::snprintf(line, sizeof(line), "key %.9g", static_cast<double>(track.times[k]));
                out += line;
                for (u32 c = 0u; c < stride; ++c) {
                    const usize index = k * stride + c;
                    const f32 value = index < track.values.size() ? track.values[index] : 0.0f;
                    std::snprintf(line, sizeof(line), " %.9g", static_cast<double>(value));
                    out += line;
                }
                out.push_back('\n');
            }
        }
        for (const ClipEvent &event : clip.events) {
            std::snprintf(line, sizeof(line), "event %.9g ", static_cast<double>(event.time));
            out += line;
            appendQuoted(out, event.name);
            out.push_back('\n');
        }
    }
    for (const StateDef &state : rig.states) {
        out += "state ";
        appendQuoted(out, state.name);
        std::snprintf(line, sizeof(line), " clip %u loop %d speed %.9g\n",
                      static_cast<unsigned>(state.clip), state.loop ? 1 : 0,
                      static_cast<double>(state.speed));
        out += line;
    }
    for (const TransitionDef &transition : rig.transitions) {
        out += "transition ";
        if (transition.from == kAnyState) {
            out += "any";
        } else {
            std::snprintf(line, sizeof(line), "%u", static_cast<unsigned>(transition.from));
            out += line;
        }
        std::snprintf(line, sizeof(line), " %u duration %.9g exit %d %.9g trigger ",
                      static_cast<unsigned>(transition.to), static_cast<double>(transition.duration),
                      transition.hasExitTime ? 1 : 0, static_cast<double>(transition.exitTime));
        out += line;
        appendQuoted(out, transition.trigger);
        out.push_back('\n');
    }
    std::snprintf(line, sizeof(line), "initial %u\n", static_cast<unsigned>(rig.initialState));
    out += line;
    return true;
}

bool parseRigAssetText(const char *text, usize length, RigAsset &out, RigError *error) noexcept
{
    out = RigAsset{};
    if (error != nullptr) {
        *error = RigError{};
    }
    if (text == nullptr) {
        setError(error, 0u, "texte rig vide");
        return false;
    }
    bool headerSeen = false;
    i32 currentClip = -1;
    i32 currentTrack = -1;
    i32 currentJoint = -1;
    u32 lineNumber = 0u;
    usize position = 0u;
    while (position < length) {
        const usize start = position;
        while (position < length && text[position] != '\n') {
            ++position;
        }
        usize end = position;
        if (position < length && text[position] == '\n') {
            ++position;
        }
        ++lineNumber;
        if (end > start && text[end - 1u] == '\r') {
            --end;
        }
        if (end == start) {
            continue;
        }
        char lineBuffer[1024];
        const usize lineLength = end - start < sizeof(lineBuffer) - 1u ? end - start
                                                                       : sizeof(lineBuffer) - 1u;
        std::memcpy(lineBuffer, text + start, lineLength);
        lineBuffer[lineLength] = '\0';
        Token tokens[kMaxTokens];
        const u32 count = tokenizeLine(lineBuffer, tokens, kMaxTokens);
        if (count == 0u) {
            continue;
        }
        if (!headerSeen) {
            if (std::strcmp(tokens[0].text, "apexrig") != 0 || count < 2u ||
                std::strcmp(tokens[1].text, "1") != 0) {
                setError(error, lineNumber, "en-tete apexrig 1 attendu");
                return false;
            }
            headerSeen = true;
            continue;
        }
        if (std::strcmp(tokens[0].text, "skeleton") == 0) {
            if (count < 2u) {
                setError(error, lineNumber, "nom de squelette manquant");
                return false;
            }
            std::snprintf(out.name, sizeof(out.name), "%s", tokens[1].text);
        } else if (std::strcmp(tokens[0].text, "joint") == 0) {
            if (count < 5u || std::strcmp(tokens[3].text, "parent") != 0) {
                setError(error, lineNumber, "joint <index> \"nom\" parent <index> attendu");
                return false;
            }
            u32 index = 0u;
            i32 parent = -1;
            if (!parseU32(tokens[1].text, index) || !parseI32(tokens[4].text, parent) ||
                index != static_cast<u32>(out.skeleton.joints.size()) ||
                parent < -1 || (parent >= 0 && static_cast<u32>(parent) >= index)) {
                setError(error, lineNumber, "joint invalide");
                return false;
            }
            Joint joint;
            std::snprintf(joint.name, sizeof(joint.name), "%s", tokens[2].text);
            joint.parent = parent;
            out.skeleton.joints.push_back(joint);
            currentJoint = static_cast<i32>(index);
        } else if (std::strcmp(tokens[0].text, "bind") == 0) {
            if (currentJoint < 0 || count < 11u) {
                setError(error, lineNumber, "bind attendu apres un joint");
                return false;
            }
            f32 values[10]{};
            for (u32 i = 0u; i < 10u; ++i) {
                if (!parseFloat(tokens[1u + i].text, values[i])) {
                    setError(error, lineNumber, "valeur bind invalide");
                    return false;
                }
            }
            Joint &joint = out.skeleton.joints[static_cast<usize>(currentJoint)];
            joint.bindTranslation = Vec3(values[0], values[1], values[2]);
            joint.bindRotation = quatNormalize(Quat(values[3], values[4], values[5], values[6]));
            joint.bindScale = Vec3(values[7], values[8], values[9]);
        } else if (std::strcmp(tokens[0].text, "ibm") == 0) {
            if (currentJoint < 0 || count < 17u) {
                setError(error, lineNumber, "ibm attendu apres un joint");
                return false;
            }
            Joint &joint = out.skeleton.joints[static_cast<usize>(currentJoint)];
            for (u32 i = 0u; i < 16u; ++i) {
                if (!parseFloat(tokens[1u + i].text, joint.inverseBind.m[i])) {
                    setError(error, lineNumber, "valeur ibm invalide");
                    return false;
                }
            }
        } else if (std::strcmp(tokens[0].text, "clip") == 0) {
            if (count < 6u || std::strcmp(tokens[2].text, "duration") != 0 ||
                std::strcmp(tokens[4].text, "loop") != 0) {
                setError(error, lineNumber, "clip \"nom\" duration <s> loop <0|1> attendu");
                return false;
            }
            f32 duration = 0.0f;
            u32 loop = 0u;
            if (!parseFloat(tokens[3].text, duration) || duration < 0.0f ||
                !parseU32(tokens[5].text, loop) || loop > 1u) {
                setError(error, lineNumber, "clip invalide");
                return false;
            }
            AnimationClip clip;
            std::snprintf(clip.name, sizeof(clip.name), "%s", tokens[1].text);
            clip.duration = duration;
            clip.loop = loop != 0u;
            out.clips.push_back(clip);
            currentClip = static_cast<i32>(out.clips.size() - 1u);
            currentTrack = -1;
        } else if (std::strcmp(tokens[0].text, "track") == 0) {
            if (currentClip < 0 || count < 5u) {
                setError(error, lineNumber, "track attendu dans un clip");
                return false;
            }
            u32 joint = 0u;
            u32 keyCount = 0u;
            TrackPath path = TrackPath::Translation;
            Interpolation interpolation = Interpolation::Linear;
            if (!parseU32(tokens[1].text, joint) || joint >= out.skeleton.joints.size() ||
                !parsePath(tokens[2].text, path) ||
                !parseInterpolation(tokens[3].text, interpolation) ||
                !parseU32(tokens[4].text, keyCount) || keyCount > 4096u) {
                setError(error, lineNumber, "track invalide");
                return false;
            }
            Track track;
            track.joint = joint;
            track.path = path;
            track.interpolation = interpolation;
            track.times.reserve(keyCount);
            track.values.reserve(static_cast<usize>(keyCount) * trackStride(track));
            AnimationClip &clip = out.clips[static_cast<usize>(currentClip)];
            clip.tracks.push_back(std::move(track));
            currentTrack = static_cast<i32>(clip.tracks.size() - 1u);
        } else if (std::strcmp(tokens[0].text, "key") == 0) {
            if (currentClip < 0 || currentTrack < 0 || count < 2u) {
                setError(error, lineNumber, "key attendue dans une track");
                return false;
            }
            AnimationClip &clip = out.clips[static_cast<usize>(currentClip)];
            Track &track = clip.tracks[static_cast<usize>(currentTrack)];
            const u32 stride = trackStride(track);
            f32 time = 0.0f;
            if (!parseFloat(tokens[1].text, time) || time < 0.0f || count < 2u + stride) {
                setError(error, lineNumber, "cle invalide");
                return false;
            }
            track.times.push_back(time);
            for (u32 c = 0u; c < stride; ++c) {
                f32 value = 0.0f;
                if (!parseFloat(tokens[2u + c].text, value)) {
                    setError(error, lineNumber, "valeur de cle invalide");
                    return false;
                }
                track.values.push_back(value);
            }
            if (time > clip.duration) {
                clip.duration = time;
            }
        } else if (std::strcmp(tokens[0].text, "event") == 0) {
            if (currentClip < 0 || count < 3u) {
                setError(error, lineNumber, "event attendu dans un clip");
                return false;
            }
            f32 time = 0.0f;
            if (!parseFloat(tokens[1].text, time) || time < 0.0f) {
                setError(error, lineNumber, "temps d'evenement invalide");
                return false;
            }
            ClipEvent event;
            event.time = time;
            std::snprintf(event.name, sizeof(event.name), "%s", tokens[2].text);
            out.clips[static_cast<usize>(currentClip)].events.push_back(event);
        } else if (std::strcmp(tokens[0].text, "state") == 0) {
            if (count < 8u || std::strcmp(tokens[2].text, "clip") != 0 ||
                std::strcmp(tokens[4].text, "loop") != 0 ||
                std::strcmp(tokens[6].text, "speed") != 0) {
                setError(error, lineNumber,
                         "state \"nom\" clip <index> loop <0|1> speed <valeur> attendu");
                return false;
            }
            u32 clip = 0u;
            u32 loop = 0u;
            f32 speed = 1.0f;
            if (tokens[1].text[0] == '\0' || !parseU32(tokens[3].text, clip) ||
                clip >= out.clips.size() || !parseU32(tokens[5].text, loop) || loop > 1u ||
                !parseFloat(tokens[7].text, speed) || speed < 0.0f) {
                setError(error, lineNumber, "etat invalide");
                return false;
            }
            StateDef state;
            std::snprintf(state.name, sizeof(state.name), "%s", tokens[1].text);
            state.clip = clip;
            state.loop = loop != 0u;
            state.speed = speed;
            out.states.push_back(state);
        } else if (std::strcmp(tokens[0].text, "transition") == 0) {
            if (count < 10u || std::strcmp(tokens[3].text, "duration") != 0 ||
                std::strcmp(tokens[5].text, "exit") != 0 ||
                std::strcmp(tokens[8].text, "trigger") != 0) {
                setError(error, lineNumber, "transition invalide");
                return false;
            }
            u32 from = kAnyState;
            if (std::strcmp(tokens[1].text, "any") != 0) {
                if (!parseU32(tokens[1].text, from)) {
                    setError(error, lineNumber, "etat source invalide");
                    return false;
                }
            }
            u32 to = 0u;
            u32 exitFlag = 0u;
            f32 duration = 0.0f;
            f32 exitTime = 0.0f;
            if (!parseU32(tokens[2].text, to) || to >= out.states.size() ||
                (from != kAnyState && from >= out.states.size()) ||
                !parseFloat(tokens[4].text, duration) || duration < 0.0f ||
                !parseU32(tokens[6].text, exitFlag) || exitFlag > 1u ||
                !parseFloat(tokens[7].text, exitTime) || exitTime < 0.0f) {
                setError(error, lineNumber, "transition invalide");
                return false;
            }
            TransitionDef transition;
            transition.from = from;
            transition.to = to;
            transition.duration = duration;
            transition.hasExitTime = exitFlag != 0u;
            transition.exitTime = exitTime;
            std::snprintf(transition.trigger, sizeof(transition.trigger), "%s", tokens[9].text);
            out.transitions.push_back(transition);
        } else if (std::strcmp(tokens[0].text, "initial") == 0) {
            if (count < 2u || !parseU32(tokens[1].text, out.initialState)) {
                setError(error, lineNumber, "etat initial invalide");
                return false;
            }
        } else {
            setError(error, lineNumber, "ligne rig inconnue");
            return false;
        }
    }
    if (!headerSeen) {
        setError(error, 0u, "en-tete apexrig 1 manquant");
        return false;
    }
    if (out.skeleton.joints.empty()) {
        setError(error, 0u, "squelette vide");
        return false;
    }
    for (const AnimationClip &clip : out.clips) {
        for (const Track &track : clip.tracks) {
            const u32 stride = trackStride(track);
            if (track.joint >= out.skeleton.joints.size() ||
                track.values.size() != track.times.size() * stride) {
                setError(error, 0u, "track incoherente");
                return false;
            }
        }
    }
    if (!out.states.empty() && out.initialState >= out.states.size()) {
        setError(error, 0u, "etat initial hors limites");
        return false;
    }
    if (out.states.empty()) {
        out.initialState = 0u;
    }
    return true;
}

bool saveRigAsset(const RigAsset &rig, const char *path, RigError *error) noexcept
{
    if (error != nullptr) {
        *error = RigError{};
    }
    if (path == nullptr || path[0] == '\0') {
        setError(error, 0u, "chemin rig vide");
        return false;
    }
    std::string text;
    if (!saveRigAssetText(rig, text)) {
        setError(error, 0u, "ecriture rig impossible");
        return false;
    }
    if (!assets::writeFile(path, reinterpret_cast<const u8 *>(text.data()), text.size())) {
        setError(error, 0u, "ecriture du fichier rig impossible");
        return false;
    }
    return true;
}

bool loadRigAsset(const char *path, RigAsset &out, RigError *error) noexcept
{
    if (error != nullptr) {
        *error = RigError{};
    }
    if (path == nullptr || path[0] == '\0') {
        setError(error, 0u, "chemin rig vide");
        return false;
    }
    std::vector<u8> bytes;
    if (!assets::readFile(path, bytes)) {
        setError(error, 0u, "lecture du fichier rig impossible");
        return false;
    }
    return parseRigAssetText(reinterpret_cast<const char *>(bytes.data()), bytes.size(), out,
                             error);
}

bool rigAssetsEqual(const RigAsset &a, const RigAsset &b) noexcept
{
    if (std::strcmp(a.name, b.name) != 0 || a.initialState != b.initialState ||
        a.skeleton.joints.size() != b.skeleton.joints.size() ||
        a.clips.size() != b.clips.size() || a.states.size() != b.states.size() ||
        a.transitions.size() != b.transitions.size()) {
        return false;
    }
    for (usize i = 0u; i < a.skeleton.joints.size(); ++i) {
        const Joint &ja = a.skeleton.joints[i];
        const Joint &jb = b.skeleton.joints[i];
        if (std::strcmp(ja.name, jb.name) != 0 || ja.parent != jb.parent ||
            !sameVec3(ja.bindTranslation, jb.bindTranslation) ||
            !sameQuat(ja.bindRotation, jb.bindRotation) ||
            !sameVec3(ja.bindScale, jb.bindScale) || !sameMat4(ja.inverseBind, jb.inverseBind)) {
            return false;
        }
    }
    for (usize i = 0u; i < a.clips.size(); ++i) {
        const AnimationClip &ca = a.clips[i];
        const AnimationClip &cb = b.clips[i];
        if (std::strcmp(ca.name, cb.name) != 0 || !nearF(ca.duration, cb.duration) ||
            ca.loop != cb.loop || ca.tracks.size() != cb.tracks.size() ||
            ca.events.size() != cb.events.size()) {
            return false;
        }
        for (usize t = 0u; t < ca.tracks.size(); ++t) {
            const Track &ta = ca.tracks[t];
            const Track &tb = cb.tracks[t];
            if (ta.joint != tb.joint || ta.path != tb.path ||
                ta.interpolation != tb.interpolation || !sameFloats(ta.times, tb.times) ||
                !sameFloats(ta.values, tb.values)) {
                return false;
            }
        }
        for (usize e = 0u; e < ca.events.size(); ++e) {
            if (!nearF(ca.events[e].time, cb.events[e].time) ||
                std::strcmp(ca.events[e].name, cb.events[e].name) != 0) {
                return false;
            }
        }
    }
    for (usize i = 0u; i < a.states.size(); ++i) {
        const StateDef &sa = a.states[i];
        const StateDef &sb = b.states[i];
        if (std::strcmp(sa.name, sb.name) != 0 || sa.clip != sb.clip || sa.loop != sb.loop ||
            !nearF(sa.speed, sb.speed)) {
            return false;
        }
    }
    for (usize i = 0u; i < a.transitions.size(); ++i) {
        const TransitionDef &ta = a.transitions[i];
        const TransitionDef &tb = b.transitions[i];
        if (ta.from != tb.from || ta.to != tb.to || !nearF(ta.duration, tb.duration) ||
            ta.hasExitTime != tb.hasExitTime || !nearF(ta.exitTime, tb.exitTime) ||
            std::strcmp(ta.trigger, tb.trigger) != 0) {
            return false;
        }
    }
    return true;
}

} // namespace apex::animation
