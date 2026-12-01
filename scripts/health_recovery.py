#!/usr/bin/env python3
"""Explicit, same-boot health recovery. Never edits the original STOP.

prepare writes only a proposal. apply requires a separately authored approval
bound to that exact proposal, rechecks the complete journal interval, and
publishes a one-use audited successor. No cross-boot or archive fallback.
Local operator/evidence files are trusted assertions, not proof of a human
identity or a hardware repair; their exact bytes are bound for review.
"""
import argparse
import contextlib
import ctypes
import difflib
import errno
import fcntl
import hashlib
import json
import os
from pathlib import Path
import pwd
import re
import runpy
import secrets
import selectors
import signal
import stat
import subprocess
import time

MAX_FILE = 8 * 1024 * 1024
APPROVAL_STATEMENT = "I reviewed the STOP resolution evidence and complete journal interval; authorize this one recovery."
SCHEMA = "dalinira-health-recovery-v1"
# Cross-boot recovery (v2 mode of the same schema). It never claims that
# unavailable history was clean: missing intervals are recorded as unverifiable
# in the plan and must be acknowledged by a different, explicit statement.
CROSS_MODE = "cross-boot"
CROSS_APPROVAL_STATEMENT = ("I reviewed the STOP resolution evidence, every listed boot-history record "
                            "and the unverifiable history gap; authorize this one cross-boot recovery.")
REVIEW_KIND = "boot-history-review"
HISTORY_MAX_BYTES = 128 * 1024 * 1024   # per boot; streamed, never held in memory
HISTORY_TIMEOUT = 120
HISTORY_MAX_FINDINGS = 4096
BOOT_START_MAX_US = 10 * 1000 * 1000      # current boot must be read from its first record
DRIVER_INIT_WINDOW_US = 120 * 1000 * 1000  # driver/GPU records acknowledgeable only during init
MAX_CHAIN = 31  # = system-health-guard.py RECOVERY_CHAIN_LINKS_MAX (test_recovery_chain_limit.py)
# Operator-approved code upgrade lineage (see code_lineage_ok).
CODE_UPGRADE_ROOT = Path(__file__).resolve().parents[1] / "scratch" / "health-code-upgrades"
CODE_UPGRADE_STATEMENT = ("I reviewed the guard and recovery code diff; authorize this one code upgrade "
                          "of the recovery audit chain.")
CODE_FILES = ("system-health-guard.py", "health_recovery.py")
MAX_UPGRADE_STEPS = 8
STORE_ROOT = Path(pwd.getpwuid(os.getuid()).pw_dir) / ".local/state/dalinira/health-recovery"
DURABLE_FORMAT = "dalinira-health-package-v3"
PERSISTENT_FILESYSTEMS = {"btrfs", "ext4", "xfs", "zfs", "f2fs", "ext3"}
MAX_PACKAGE_BYTES = 64 * 1024 * 1024
COMPAT_STATEMENT = ("I reviewed the exact legacy plan, original evidence paths and SHA-256 values; "
                    "authorize these byte-identical evidence copies.")
OPERATOR_RESULT_STATEMENT = ("I independently verified the persisted transaction and its bound evidence; "
                             "record this outcome without repeating apply.")
COMMITTED, INCOMPLETE, INDETERMINATE = "COMMITTED", "INCOMPLETE", "INDETERMINATE"


class PublicationError(RuntimeError):
    def __init__(self, status, reason):
        self.publication_status = status
        super().__init__(f"{status}: {reason}")


def path_parts(path):
    path = Path(path).absolute()
    require(path.anchor == "/" and ".." not in path.parts, "unsafe absolute path")
    return path


@contextlib.contextmanager
def directory_fd(path):
    """Walk from / without following symlinks, retaining the final directory fd."""
    path = path_parts(path)
    flags = os.O_PATH | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC
    fd = os.open("/", flags)
    try:
        for name in path.parts[1:]:
            try:
                child = os.open(name, flags, dir_fd=fd)
            except OSError as error:
                if error.errno in (errno.ENOTDIR, errno.ELOOP):
                    raise RuntimeError("artifact parent is not a safe directory") from error
                raise
            os.close(fd)
            fd = child
        child = os.open(".", os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC, dir_fd=fd)
        try:
            yield child
        finally:
            os.close(child)
    finally:
        os.close(fd)


def own_directory(fd, *, private=False):
    info = os.fstat(fd)
    mode = stat.S_IMODE(info.st_mode)
    require(info.st_uid == os.getuid() and (mode == 0o700 if private else not mode & 0o022),
            "artifact parent must be operator-owned and not group/world writable")


def safe_name(name):
    require(isinstance(name, str) and re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}", name),
            "unsafe package name")
    return name


def read_member(parent, name, *, immutable=False, limit=MAX_FILE):
    flags = os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW | os.O_CLOEXEC
    fd = os.open(name, flags, dir_fd=parent)
    with os.fdopen(fd, "rb") as stream:
        info = os.fstat(stream.fileno())
        mode = stat.S_IMODE(info.st_mode)
        require(stat.S_ISREG(info.st_mode), "regular file required")
        require(info.st_nlink == 1, "hard-linked artifact refused")
        require(info.st_uid == os.getuid() and (mode == 0o400 if immutable else not mode & 0o022),
                "artifact must be operator-owned and not group/world writable, with immutable mode when required")
        require(info.st_size <= limit, "file exceeds recovery evidence bound")
        data = stream.read(limit + 1)
        require(len(data) <= limit, "file exceeds recovery evidence bound")
        return data


def mount_id_for_fd(fd):
    with open(f"/proc/self/fdinfo/{fd}") as info:
        mount = next((line.split()[1] for line in info if line.startswith("mnt_id:")), "")
    require(bool(mount), "cannot establish recovery mount ID")
    return mount


def filesystem_for_fd(fd):
    mount = mount_id_for_fd(fd)
    with open("/proc/self/mountinfo") as mounts:
        for line in mounts:
            left, right = line.rstrip("\n").split(" - ", 1)
            if left.split()[0] == mount:
                return right.split()[0], left.split()[5].split(",")
    raise RuntimeError("cannot establish recovery filesystem")


@contextlib.contextmanager
def store_directory(name=None):
    flags = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC
    with directory_fd(STORE_ROOT.parent) as container, contextlib.ExitStack() as stack:
        own_directory(container, private=True)
        root = os.open(STORE_ROOT.name, flags, dir_fd=container)
        stack.callback(os.close, root)
        own_directory(root, private=True)
        filesystem, options = filesystem_for_fd(root)
        require(filesystem in PERSISTENT_FILESYSTEMS and "rw" in options,
                "recovery store must be on a supported writable persistent filesystem")
        if name is None:
            yield root
            return
        fd = os.open(safe_name(name), flags, dir_fd=root)
        try:
            own_directory(fd, private=True)
            require(mount_id_for_fd(fd) == mount_id_for_fd(root), "store directory crosses mount")
            yield fd
        finally:
            os.close(fd)


def write_member(parent, name, data, mode=0o400):
    fd = os.open(name, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, mode, dir_fd=parent)
    with os.fdopen(fd, "wb") as stream:
        stream.write(data)
        stream.flush()
        os.fsync(stream.fileno())


def rename_exclusive(parent, before, after):
    libc = ctypes.CDLL(None, use_errno=True)
    if libc.renameat2(parent, os.fsencode(before), parent, os.fsencode(after), 1):
        errno = ctypes.get_errno()
        raise OSError(errno, os.strerror(errno), after)


def publish_directory(parent, name, files, *, nested=()):
    """Publish one complete private directory. Preserve failed staging for inspection."""
    name = safe_name(name)
    temporary = ".pending-" + name + "-" + secrets.token_hex(8)
    os.mkdir(temporary, 0o700, dir_fd=parent)
    child = os.open(temporary, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW, dir_fd=parent)
    try:
        for member, data, mode in files:
            write_member(child, safe_name(member), data, mode)
        for directory, members in nested:
            publish_directory(child, directory, members)
        os.fsync(child)
        rename_exclusive(parent, temporary, name)
        os.fsync(parent)
    finally:
        os.close(child)


def publish_file(path, data, *, replace=False, mode=0o400):
    path = path_parts(path)
    with directory_fd(path.parent) as parent:
        own_directory(parent)
        temporary = ".pending-" + path.name + "-" + secrets.token_hex(8)
        write_member(parent, temporary, data, mode)
        if replace:
            os.replace(temporary, path.name, src_dir_fd=parent, dst_dir_fd=parent)
        else:
            rename_exclusive(parent, temporary, path.name)
        os.fsync(parent)
        with directory_fd(path.parent) as current:
            before, after = os.fstat(parent), os.fstat(current)
            require((before.st_dev, before.st_ino) == (after.st_dev, after.st_ino),
                    "publication directory changed during write")


def publication_token(intent_raw):
    return encode({"format": DURABLE_FORMAT, "intentSha256": digest(intent_raw)})


def publication_identity(name, intent_raw):
    hashes = {"intentSha256": digest(intent_raw), "commitSha256": digest(publication_token(intent_raw))}
    return {"operationId": digest(encode({"name": name, **hashes})), **hashes}


def rename_publication(parent, name, intent_raw, *, replace=False):
    """Publish the transaction token and sync its final directory entry."""
    temporary = ".pending-" + name + "-" + secrets.token_hex(8)
    write_member(parent, temporary, publication_token(intent_raw))
    os.fsync(parent)
    if replace:
        os.replace(temporary, name, src_dir_fd=parent, dst_dir_fd=parent)
    else:
        rename_exclusive(parent, temporary, name)
    os.fsync(parent)


def observed_result(name, intent_raw):
    return encode({"format": DURABLE_FORMAT, "kind": "rename-and-directory-fsync-returned",
                   **publication_identity(name, intent_raw)})


def commit_publication(parent, name, intent_raw, *, replace=False):
    # Record the actual return of the publication function, not the eventual
    # exit status of this CLI or Guard. An exception or death before that
    # observation leaves an indeterminate transaction and no new observation.
    fcntl.flock(parent, fcntl.LOCK_EX | fcntl.LOCK_NB)
    try:
        rename_publication(parent, name, intent_raw, replace=replace)
        observed = name + ".observed"
        temporary = ".pending-" + observed + "-" + secrets.token_hex(8)
        write_member(parent, temporary, observed_result(name, intent_raw))
        os.fsync(parent)
        if replace:
            os.replace(temporary, observed, src_dir_fd=parent, dst_dir_fd=parent)
        else:
            rename_exclusive(parent, temporary, observed)
        os.fsync(parent)
    finally:
        fcntl.flock(parent, fcntl.LOCK_UN)


def commit_path(path, intent_raw, *, replace=False):
    with directory_fd(path.parent) as parent:
        own_directory(parent)
        commit_publication(parent, path.name, intent_raw, replace=replace)


def operator_result_name(name, intent_raw):
    return "operator-result-" + publication_identity(name, intent_raw)["operationId"] + ".json"


def validate_operator_result(raw, evidence_raw, identity):
    result, evidence = document(raw), document(evidence_raw)
    require(set(result) == {"schema", "action", *identity, "operator", "statement", "evidenceSha256"}
            and result["schema"] == SCHEMA and result["action"] == "resolve-indeterminate-publication"
            and all(result[key] == value for key, value in identity.items())
            and isinstance(result["operator"], str) and result["operator"].strip()
            and result["statement"] == OPERATOR_RESULT_STATEMENT
            and result["evidenceSha256"] == digest(evidence_raw), "operator result or evidence binding mismatch")
    require(set(evidence) == {*identity, "method", "assessment"}
            and all(evidence[key] == value for key, value in identity.items())
            and evidence["method"] == "independent-persisted-readback"
            and isinstance(evidence["assessment"], str) and len(evidence["assessment"].strip()) >= 20,
            "independent persisted readback evidence required")


def publication_status(parent, name, intent_raw):
    """Classify verification evidence without replaying or modifying data."""
    try:
        raw = read_member(parent, name, immutable=True)
        if raw != publication_token(intent_raw):
            return INCOMPLETE
        operator = operator_result_name(name, intent_raw)
        try:
            result_raw = read_member(parent, operator, immutable=True)
        except FileNotFoundError:
            operator = None
        if operator is not None:
            bundle = document(result_raw)
            require(set(bundle) == {"result", "evidence"}
                    and all(isinstance(value, str) for value in bundle.values()), "invalid operator result archive")
            validate_operator_result(bundle["result"].encode(), bundle["evidence"].encode(),
                                     publication_identity(name, intent_raw))
            proof_name = operator
        else:
            proof_name = name + ".observed"
            try:
                result_raw = read_member(parent, proof_name, immutable=True)
            except FileNotFoundError:
                return INDETERMINATE
            if result_raw != observed_result(name, intent_raw):
                other = document(result_raw)
                hashes = {key: other.get(key) for key in ("intentSha256", "commitSha256")}
                require(set(other) == {"format", "kind", "operationId", *hashes}
                        and other["format"] == DURABLE_FORMAT
                        and other["kind"] == "rename-and-directory-fsync-returned"
                        and all(_is_sha(value) for value in hashes.values())
                        and other["operationId"] == digest(encode({"name": name, **hashes})),
                        "malformed publication observation")
                return INDETERMINATE
        # A successful resync does not substitute for an observation or an
        # operator's independently bound evidence. Recheck the exact bytes
        # after confirming the final directory entries are synced.
        os.fsync(parent)
        if (read_member(parent, name, immutable=True) != raw
                or read_member(parent, publication_intent_name(name), immutable=True) != intent_raw
                or read_member(parent, proof_name, immutable=True) != result_raw):
            return INDETERMINATE
        return COMMITTED
    except FileNotFoundError:
        return INCOMPLETE
    except OSError as error:
        return INCOMPLETE if error.errno in (errno.ELOOP, errno.ENOTDIR) else INDETERMINATE
    except (RuntimeError, ValueError, KeyError, TypeError):
        return INCOMPLETE


def require_committed(parent, name, intent_raw, reason):
    status = publication_status(parent, name, intent_raw)
    if status != COMMITTED:
        raise PublicationError(status, reason)


def require_committed_path(path, intent_raw, reason):
    with directory_fd(path.parent) as parent:
        own_directory(parent)
        require_committed(parent, path.name, intent_raw, reason)


def publication_intent_name(name):
    if name == ".activation-commit":
        return ".activation-intent"
    require(name.endswith(".commit") and name != ".commit", "expected a publication commit path")
    return name.removesuffix(".commit") + ".intent"


def transaction_names(path):
    path = path_parts(path)
    return path, publication_intent_name(path.name)


def describe_publication(commit):
    path, intent = transaction_names(commit)
    try:
        with directory_fd(path.parent) as fd:
            own_directory(fd)
            raw = read_member(fd, intent, immutable=True)
            document(raw)
            return {"status": publication_status(fd, path.name, raw), **publication_identity(path.name, raw)}
    except FileNotFoundError:
        return {"status": INCOMPLETE}
    except OSError as error:
        return {"status": INCOMPLETE if error.errno in (errno.ELOOP, errno.ENOTDIR) else INDETERMINATE}
    except (RuntimeError, ValueError):
        return {"status": INCOMPLETE}


def record_operator_result(commit, result_path, evidence_path):
    path, intent = transaction_names(commit)
    result_raw, evidence_raw = read_bytes(result_path), read_bytes(evidence_path)
    with directory_fd(path.parent) as fd:
        own_directory(fd)
        # This only appends a separate adjudication. It cannot publish missing
        # transaction data, change the intent or repeat any part of apply.
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        raw = read_member(fd, intent, immutable=True)
        document(raw)
        validate_operator_result(result_raw, evidence_raw, publication_identity(path.name, raw))
        require(publication_status(fd, path.name, raw) == INDETERMINATE,
                "operator result requires an indeterminate, complete publication token")
        require(read_member(fd, path.name, immutable=True) == publication_token(raw),
                "publication data changed")
        name = operator_result_name(path.name, raw)
        bundle = encode({"result": result_raw.decode(), "evidence": evidence_raw.decode()})
        require(len(bundle) <= MAX_FILE, "operator result archive exceeds bound")
        temporary = ".pending-" + name + "-" + secrets.token_hex(8)
        write_member(fd, temporary, bundle)
        os.fsync(fd)
        require(read_member(fd, intent, immutable=True) == raw, "publication intent changed")
        rename_exclusive(fd, temporary, name)
        os.fsync(fd)
        require_committed(fd, path.name, raw, "operator result could not be verified")
        return path.with_name(name)


def absent_fence(path):
    with directory_fd(path.parent) as parent:
        names = os.listdir(parent)
    return path.name not in names and not any(name.startswith(".pending-" + path.name + "-") for name in names)


def encode(value):
    return (json.dumps(value, sort_keys=True, ensure_ascii=True, separators=(",", ":")) + "\n").encode()


def digest(data):
    return hashlib.sha256(data).hexdigest()


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def safe_parent(path):
    parent = Path(path).absolute().parent
    info = parent.lstat()
    require(stat.S_ISDIR(info.st_mode) and info.st_uid == os.getuid() and not info.st_mode & 0o022,
            "artifact parent must be operator-owned, non-symlink and not group/world writable")


def read_bytes(path):
    path = path_parts(path)
    with directory_fd(path.parent) as parent:
        own_directory(parent)
        return read_member(parent, path.name)


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, "duplicate JSON field")
        result[key] = value
    return result


def document(data):
    value = json.loads(data, object_pairs_hook=unique_object)
    require(isinstance(value, dict), "JSON object required")
    return value


def current_boot():
    return Path("/proc/sys/kernel/random/boot_id").read_text().strip()


def guard_module():
    return runpy.run_path(str(Path(__file__).with_name("system-health-guard.py")))


def code_hashes():
    return {name: digest(read_bytes(Path(__file__).with_name(name))) for name in
            ("system-health-guard.py", "health_recovery.py")}


def code_sources():
    return {name: read_bytes(Path(__file__).with_name(name)) for name in CODE_FILES}


def absolute(path):
    # Do not silently resolve a symlink to another approved artifact.
    value = Path(path).absolute()
    require(not value.is_symlink(), "symlink not permitted")
    return str(value)


SNAPSHOT_KIND = "evidence-snapshot"
SNAPSHOT_MANIFEST = "SNAPSHOT.json"
MAX_SNAPSHOT_FILES = 128


def snapshot_files(sources, directory, now=None):
    """Copy evidence into a new private, read-only snapshot (never overwrites).

    Later edits of the source files cannot change bound history evidence; any
    change of the snapshot itself invalidates every plan/successor using it.
    """
    directory = Path(absolute(directory))
    require(not os.path.lexists(directory), "snapshot directory must be new")
    require(isinstance(sources, (list, tuple)) and 1 <= len(sources) <= MAX_SNAPSHOT_FILES,
            "bounded snapshot sources required")
    safe_parent(directory)
    # Validate and read every source before anything is created.
    contents, seen = [], set()
    for source in sources:
        source = absolute(source)  # refuses a symlinked final component
        require(source not in seen, "duplicate snapshot source")
        seen.add(source)
        contents.append((source, read_bytes(source)))  # O_NOFOLLOW, owner/mode/size checks
    directory.mkdir(mode=0o700)
    info = os.lstat(directory)
    require(stat.S_ISDIR(info.st_mode) and stat.S_IMODE(info.st_mode) == 0o700, "snapshot directory must be 0700")
    records = []
    for index, (source, raw) in enumerate(contents):
        name = "%03d-%s" % (index, re.sub(r"[^A-Za-z0-9._-]", "_", Path(source).name)[:80])
        write_new(directory / name, raw, 0o400)
        records.append({"source": source, "path": str(directory / name), "sha256": digest(raw), "size": len(raw)})
    manifest = {"schema": SCHEMA, "kind": SNAPSHOT_KIND, "createdAt": int(time.time() if now is None else now),
                "directory": str(directory), "files": records}
    write_new(directory / SNAPSHOT_MANIFEST, encode(manifest), 0o400)
    return str(directory / SNAPSHOT_MANIFEST)


def _immutable_member(path, directory):
    info = os.lstat(path)  # a symlink is never followed or accepted
    require(stat.S_ISREG(info.st_mode) and info.st_uid == os.getuid()
            and stat.S_IMODE(info.st_mode) == 0o400 and info.st_nlink == 1,
            "snapshot file must be a regular, operator-owned, 0400, single-link file: " + str(path))
    require(Path(path).parent == directory, "snapshot file outside its snapshot directory")


def snapshot_manifest(path):
    """Verify a snapshot completely; returns (manifest digest, {path: sha256})."""
    path = Path(absolute(path))
    require(path.name == SNAPSHOT_MANIFEST, "snapshot manifest required")
    directory = path.parent
    info = os.lstat(directory)
    require(stat.S_ISDIR(info.st_mode) and info.st_uid == os.getuid() and stat.S_IMODE(info.st_mode) == 0o700,
            "snapshot directory must be operator-owned, non-symlink and 0700")
    _immutable_member(path, directory)
    raw = read_bytes(path)
    manifest = document(raw)
    require(manifest.get("schema") == SCHEMA and manifest.get("kind") == SNAPSHOT_KIND
            and manifest.get("directory") == str(directory), "invalid snapshot manifest")
    files = manifest.get("files")
    require(isinstance(files, list) and 1 <= len(files) <= MAX_SNAPSHOT_FILES, "invalid snapshot file list")
    entries = {}
    for item in files:
        require(isinstance(item, dict) and set(item) == {"source", "path", "sha256", "size"}
                and isinstance(item["path"], str) and item["path"] not in entries, "invalid snapshot record")
        member = Path(item["path"])
        require(member.name != SNAPSHOT_MANIFEST, "invalid snapshot record")
        _immutable_member(member, directory)
        data = read_bytes(member)
        require(digest(data) == item["sha256"] and len(data) == item["size"], "snapshot evidence changed")
        entries[item["path"]] = item["sha256"]
    present = {p.name for p in directory.iterdir()}
    require(present == {Path(p).name for p in entries} | {SNAPSHOT_MANIFEST},
            "unexpected or missing files in snapshot directory")
    return digest(raw), entries


def evidence_bundle(path, source_sha, stop, snapshot=None, *, manifest=None, reader=None):
    reader = read_bytes if reader is None else reader
    raw = reader(path) if manifest is None else manifest
    evidence = document(raw)
    require(evidence.get("status") == "PASS" and evidence.get("conclusion") == "resolved",
            "reviewed PASS resolution evidence required")
    require(evidence.get("sourceStateSha256") == source_sha and
            evidence.get("stopSha256") == digest(stop.encode()), "evidence does not resolve this exact STOP")
    require(isinstance(evidence.get("explanation"), str) and evidence["explanation"].strip(),
            "resolution explanation required")
    files = evidence.get("files")
    require(isinstance(files, list) and 1 <= len(files) <= 64, "bounded evidence files required")
    seen = set()
    for item in files:
        require(isinstance(item, dict) and set(item) == {"path", "sha256"}, "invalid evidence file record")
        require(isinstance(item["path"], str) and Path(item["path"]).is_absolute(), "absolute evidence path required")
        require(item["path"] not in seen, "duplicate evidence path")
        seen.add(item["path"])
        if snapshot is not None:
            require(snapshot.get(item["path"]) == item["sha256"], "evidence file is not in the bound snapshot")
        require(digest(reader(item["path"])) == item["sha256"], "resolution evidence changed")
    return digest(raw)


def position(cursor):
    """Recovery needs a provably contiguous, single journal sequence stream.

    Unlike ordinary monitoring, recovery cannot infer completeness from just
    an available start/end anchor. Rotated-away middle records must fail too.
    Multiple sequence streams are conservatively unsupported in v1.
    """
    require(isinstance(cursor, str), "journal cursor must be a string")
    fields = {}
    for part in cursor.split(";"):
        key, separator, value = part.partition("=")
        require(separator and key not in fields, "invalid journal cursor fields")
        fields[key] = value
    for key in ("s", "b"):
        require(re.fullmatch(r"[0-9a-fA-F]{32}", fields.get(key, "")), "journal sequence/boot identity unavailable")
    require(re.fullmatch(r"[0-9a-fA-F]{1,16}", fields.get("i", "")), "journal sequence number unavailable")
    return fields["s"].lower(), fields["b"].lower(), int(fields["i"], 16)


def interval(source, reader, classify):
    stream, source_boot, sequence = position(source["cursor"])
    require(source_boot == source["boot"].replace("-", "").lower(), "source cursor boot mismatch")
    entries, end = reader(source["cursor"])
    require(isinstance(entries, list) and len(entries) <= 100000, "bounded journal interval required")
    seen = set()
    for entry in entries:
        require(isinstance(entry, dict) and isinstance(entry.get("MESSAGE"), str), "invalid journal entry")
        cursor = entry.get("__CURSOR")
        require(isinstance(cursor, str) and cursor and not any(c.isspace() for c in cursor)
                and cursor != source["cursor"] and cursor not in seen, "invalid journal cursor sequence")
        seen.add(cursor)
        next_stream, next_boot, next_sequence = position(cursor)
        require(next_stream == stream and next_boot == source_boot, "journal sequence stream changed; completeness unproven")
        require(next_sequence == sequence + 1, "journal sequence gap; completeness unproven")
        sequence = next_sequence
        boot = entry.get("_BOOT_ID")
        require(isinstance(boot, str) and boot.replace("-", "") == source["boot"].replace("-", ""),
                "journal entry boot missing or changed")
        require(not classify(entry), "unresolved/new health problem since STOP; recovery refused")
    require(end == (entries[-1]["__CURSOR"] if entries else source["cursor"]), "journal tail mismatch")
    return entries, end


def registry_path(source_path, sha):
    return str(Path(source_path).with_name(Path(source_path).name + ".recovery-" + sha + ".json"))


def require_available(marker):
    require(not incomplete_recovery(marker)
            and not any(os.path.lexists(str(marker) + suffix) for suffix in ("", ".intent", ".pending", ".commit")),
            "recovery already reserved/consumed or incomplete")


def incomplete_recovery(marker):
    path = path_parts(marker)
    with directory_fd(path.parent) as fd:
        names = set(os.listdir(fd))
    intent = path.name + ".intent"
    terminal = path.name + ".commit"
    return (path.name + ".pending" in names
            or (intent in names and (path.name not in names or terminal not in names))
            or (terminal in names and intent not in names)
            or any(name.startswith((".pending-" + intent + "-",
                                    ".pending-" + path.name + ".pending-")) for name in names))


# ---------------------------------------------------------------------------
# Operator-approved code upgrade lineage
# ---------------------------------------------------------------------------
# check_plan binds every recovery plan to the exact guard/recovery code that
# prepared it. A code change would therefore invalidate every historical
# successor. An upgrade record carries the chain across exactly one code change:
# FROM code archive + diff + operator approval + activation receipt, all
# immutable. Validation is read-only and fail closed; only the operator-written
# approval makes a record usable, and only the NEW code can activate it.

def _is_sha(value):
    return isinstance(value, str) and re.fullmatch(r"[0-9a-f]{64}", value) is not None


def _hash_map(value):
    return (isinstance(value, dict) and set(value) == set(CODE_FILES)
            and all(_is_sha(item) for item in value.values()))


def _private_dir(path):
    info = os.lstat(path)  # never follow a symlink
    require(stat.S_ISDIR(info.st_mode) and info.st_uid == os.getuid() and stat.S_IMODE(info.st_mode) == 0o700,
            "upgrade directory must be operator-owned, non-symlink and 0700: " + str(path))


def _immutable_bytes(path):
    path = Path(path)
    _immutable_member(path, path.parent)
    return read_bytes(path)


def _upgrade_directory(directory):
    directory = Path(absolute(directory))
    require(directory.parent in (Path(CODE_UPGRADE_ROOT).absolute(), STORE_ROOT / "upgrades"),
            "upgrade directory must be directly under an approved upgrade root")
    _private_dir(directory)
    return directory


def code_upgrade_approval_check(approval, upgrade, upgrade_sha, when):
    require(isinstance(approval, dict)
            and set(approval) == {"schema", "action", "upgradeSha256", "operator", "statement", "approvedAt", "expiresAt"},
            "invalid code upgrade approval")
    require(approval["schema"] == SCHEMA and approval["action"] == "approve-code-upgrade",
            "explicit operator code upgrade approval required")
    require(approval["upgradeSha256"] == upgrade_sha, "approval is for a different code upgrade")
    require(approval["statement"] == CODE_UPGRADE_STATEMENT and isinstance(approval["operator"], str)
            and approval["operator"].strip(), "named operator and explicit approval statement required")
    start, end, prepared = approval["approvedAt"], approval["expiresAt"], upgrade["preparedAt"]
    require(type(start) is int and type(end) is int and type(prepared) is int and type(when) is int,
            "integer approval times required")
    require(prepared <= start <= when < end <= start + 3600 and when - prepared <= 3600,
            "code upgrade approval expired, premature, or stale")


def read_code_upgrade(directory, *, state="any"):
    """Validate one upgrade directory without writing. state: any | prepared | active.

    Returns (upgrade, upgrade_raw, approval_raw|None, receipt|None).
    """
    directory = _upgrade_directory(directory)
    names = {p.name for p in directory.iterdir()}
    base = {"archive", "diff.txt", "upgrade.json"}
    durable = directory.parent == STORE_ROOT / "upgrades"
    activation_names = {"activation", ".activation-intent", ".activation-commit"} if durable else {
        "approval.json", "receipt.json"}
    supplementary = set()
    if durable:
        supplementary = {name for name in names if name == ".activation-commit.observed"
                         or re.fullmatch(r"operator-result-[0-9a-f]{64}\.json", name)
                         or name.startswith((".pending-.activation-commit-", ".pending-.activation-commit.observed-"))}
    require(base <= names <= base | {"review.md"} | activation_names | supplementary,
            "unexpected or missing upgrade files")
    upgrade_raw = _immutable_bytes(directory / "upgrade.json")
    upgrade = document(upgrade_raw)
    require(set(upgrade) == {"schema", "action", "id", "preparedAt", "from", "to", "archiveSha256", "diffSha256", "reviewSha256"}
            and upgrade["schema"] == SCHEMA and upgrade["action"] == "code-upgrade"
            and isinstance(upgrade["id"], str) and re.fullmatch(r"[0-9a-f]{32}", upgrade["id"])
            and type(upgrade["preparedAt"]) is int
            and _hash_map(upgrade["from"]) and _hash_map(upgrade["to"]) and _hash_map(upgrade["archiveSha256"])
            and _is_sha(upgrade["diffSha256"])
            and (upgrade["reviewSha256"] is None or _is_sha(upgrade["reviewSha256"])), "invalid code upgrade record")
    require(upgrade["from"] != upgrade["to"] and upgrade["archiveSha256"] == upgrade["from"], "inconsistent code upgrade record")
    archive = directory / "archive"
    _private_dir(archive)
    require({p.name for p in archive.iterdir()} == set(CODE_FILES), "unexpected or missing archive files")
    for name in CODE_FILES:
        require(digest(_immutable_bytes(archive / name)) == upgrade["archiveSha256"][name], "code archive changed")
    require(digest(_immutable_bytes(directory / "diff.txt")) == upgrade["diffSha256"], "code upgrade diff changed")
    require(("review.md" in names) == (upgrade["reviewSha256"] is not None), "review document mismatch")
    if "review.md" in names:
        require(digest(_immutable_bytes(directory / "review.md")) == upgrade["reviewSha256"], "review document changed")
    approval_raw, receipt = None, None
    if state == "prepared":
        require(not (names & activation_names or supplementary), "code upgrade already approved/activated")
        return upgrade, upgrade_raw, None, None
    upgrade_directory = directory
    if durable and (names & activation_names or supplementary):
        if not activation_names <= names:
            raise PublicationError(INCOMPLETE, "incomplete upgrade activation")
        directory = upgrade_directory / "activation"
        _private_dir(directory)
        names = {p.name for p in directory.iterdir()}
        require(names == {"approval.json", "receipt.json"}, "incomplete upgrade activation")
    if "approval.json" in names:
        approval_raw = _immutable_bytes(directory / "approval.json")
    if "receipt.json" in names:
        require(approval_raw is not None, "receipt without approval")
        receipt_raw = _immutable_bytes(directory / "receipt.json")
        receipt = document(receipt_raw)
        require(set(receipt) == {"schema", "upgradeSha256", "approvalSha256", "activatedAt", "from", "to"}
                and receipt["schema"] == SCHEMA and receipt["upgradeSha256"] == digest(upgrade_raw)
                and receipt["approvalSha256"] == digest(approval_raw) and type(receipt["activatedAt"]) is int
                and receipt["from"] == upgrade["from"] and receipt["to"] == upgrade["to"], "invalid code upgrade receipt")
        code_upgrade_approval_check(document(approval_raw), upgrade, digest(upgrade_raw), receipt["activatedAt"])
        if durable:
            intent_raw = _immutable_bytes(upgrade_directory / ".activation-intent")
            require(document(intent_raw) == upgrade_intent(upgrade_raw, receipt_raw), "upgrade intent changed")
            require(not any(name.startswith("operator-result-")
                            and name != operator_result_name(".activation-commit", intent_raw)
                            for name in supplementary), "unexpected upgrade operator result")
            require_committed_path(upgrade_directory / ".activation-commit", intent_raw,
                                   "incomplete upgrade activation")
    if state == "active":
        require(receipt is not None, "code upgrade is not activated")
    return upgrade, upgrade_raw, approval_raw, receipt


def _upgrade_directories():
    result = []
    legacy = Path(CODE_UPGRADE_ROOT).absolute()
    if os.path.lexists(legacy):
        with directory_fd(legacy) as fd:
            own_directory(fd)
            result.extend(legacy / name for name in sorted(os.listdir(fd)))
    if os.path.lexists(STORE_ROOT):
        with store_directory("upgrades") as fd:
            result.extend(STORE_ROOT / "upgrades" / name for name in sorted(os.listdir(fd))
                          if not name.startswith("."))
    return result


def code_lineage_ok(hashes):
    """Read-only: may a plan bound to `hashes` be honoured by the running code?

    True if hashes are the running code, or if exactly one fully valid, approved
    and activated upgrade chain (at most MAX_UPGRADE_STEPS links, no forks, no
    cycles) leads from `hashes` to the running code. Anything else is False.
    """
    try:
        current = code_hashes()
        if not _hash_map(hashes):
            return False
        if hashes == current:
            return True
        directories = _upgrade_directories()
        position, seen = hashes, set()
        for _ in range(MAX_UPGRADE_STEPS):
            if position == current:
                return True
            key = json.dumps(position, sort_keys=True)
            if key in seen:
                return False
            seen.add(key)
            matches = {}
            for directory in directories:
                try:
                    upgrade, upgrade_raw, approval_raw, receipt = read_code_upgrade(directory, state="active")
                except PublicationError:
                    # An incomplete candidate for the current edge is not
                    # equivalent to a missing or unrelated upgrade.
                    candidate = document(_immutable_bytes(directory / "upgrade.json"))
                    if candidate.get("from") == position:
                        raise
                    continue
                except (OSError, RuntimeError, ValueError, KeyError, TypeError):
                    continue  # an invalid record is never a usable link
                if upgrade["from"] == position:
                    identity = (digest(upgrade_raw), digest(approval_raw), digest(encode(receipt)))
                    if identity in matches:
                        if directory.parent in matches[identity][1]:
                            return False
                        matches[identity][1].add(directory.parent)
                    else:
                        matches[identity] = (upgrade, {directory.parent})
            if len(matches) != 1:
                return False
            position = next(iter(matches.values()))[0]["to"]
        return position == current
    except PublicationError:
        raise
    except (OSError, RuntimeError, ValueError, KeyError, TypeError):
        return False


def prepare_code_upgrade(from_dir, out, review=None, *, now=None):
    """Write the FROM archive, diff and upgrade.json. Never writes approval or receipt."""
    out = Path(absolute(out))
    durable = out.parent == STORE_ROOT / "upgrades"
    require(durable or out.parent == Path(CODE_UPGRADE_ROOT).absolute(),
            "upgrade directory must be directly under an approved upgrade root")
    require(not os.path.lexists(out), "upgrade directory must be new")
    safe_parent(out)
    new, to = code_sources(), code_hashes()
    require(all(digest(new[name]) == to[name] for name in CODE_FILES), "running code changed while preparing")
    old = {name: read_bytes(Path(absolute(from_dir)) / name) for name in CODE_FILES}
    before = {name: digest(old[name]) for name in CODE_FILES}
    require(before != to, "code unchanged: no upgrade needed")
    review_raw = read_bytes(absolute(review)) if review is not None else None
    diff = "".join("".join(difflib.unified_diff(
        old[name].decode("utf-8", "surrogateescape").splitlines(keepends=True),
        new[name].decode("utf-8", "surrogateescape").splitlines(keepends=True),
        "a/" + name, "b/" + name)) for name in CODE_FILES).encode("utf-8", "surrogateescape")
    upgrade = {"schema": SCHEMA, "action": "code-upgrade", "id": secrets.token_hex(16),
               "preparedAt": int(time.time() if now is None else now), "from": before, "to": to,
               "archiveSha256": dict(before), "diffSha256": digest(diff),
               "reviewSha256": digest(review_raw) if review_raw is not None else None}
    if durable:
        raw = encode(upgrade)
        members = [("diff.txt", diff, 0o400), ("upgrade.json", raw, 0o400)]
        if review_raw is not None:
            members.append(("review.md", review_raw, 0o400))
        with store_directory("upgrades") as parent:
            publish_directory(parent, out.name, members,
                              nested=[("archive", [(name, old[name], 0o400) for name in CODE_FILES])])
        return str(out), digest(raw)
    out.mkdir(mode=0o700)
    (out / "archive").mkdir(mode=0o700)
    for name in CODE_FILES:
        write_new(out / "archive" / name, old[name], 0o400)
    write_new(out / "diff.txt", diff, 0o400)
    if review_raw is not None:
        write_new(out / "review.md", review_raw, 0o400)
    raw = encode(upgrade)
    write_new(out / "upgrade.json", raw, 0o400)
    return str(out), digest(raw)


def upgrade_intent(upgrade_raw, receipt_raw):
    return {"upgradeSha256": digest(upgrade_raw), "receiptSha256": digest(receipt_raw)}


def activate_code_upgrade(directory, approval_path, *, now=None):
    """Run by the NEW code after the operator installed it and wrote approval.json elsewhere."""
    directory = _upgrade_directory(directory)
    upgrade, upgrade_raw, _, _ = read_code_upgrade(directory, state="prepared")
    require(code_hashes() == upgrade["to"], "running code is not the upgrade target")
    when = int(time.time() if now is None else now)
    approval_raw = read_bytes(approval_path)
    code_upgrade_approval_check(document(approval_raw), upgrade, digest(upgrade_raw), when)
    receipt = {"schema": SCHEMA, "upgradeSha256": digest(upgrade_raw), "approvalSha256": digest(approval_raw),
               "activatedAt": when, "from": upgrade["from"], "to": upgrade["to"]}
    receipt_raw = encode(receipt)
    durable = directory.parent == STORE_ROOT / "upgrades"
    with directory_fd(directory.parent) as parent:
        lock = os.open(".activation-lock", os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW, 0o600, dir_fd=parent)
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            read_code_upgrade(directory, state="prepared")
            for other in _upgrade_directories():
                if other == directory or not any(os.path.lexists(other / name)
                                                 for name in ("receipt.json", "activation", ".activation-intent",
                                                              ".activation-commit")):
                    continue
                require(read_code_upgrade(other, state="active")[0]["from"] != upgrade["from"],
                        "another activated upgrade already leaves this code version (no forks)")
            if durable:
                intent = encode(upgrade_intent(upgrade_raw, receipt_raw))
                publish_file(directory / ".activation-intent", intent)
                with directory_fd(directory) as fd:
                    publish_directory(fd, "activation",
                                      [("approval.json", approval_raw, 0o400), ("receipt.json", receipt_raw, 0o400)])
                    commit_publication(fd, ".activation-commit", intent)
            else:
                write_new(directory / "approval.json", approval_raw, 0o400)
                write_new(directory / "receipt.json", receipt_raw, 0o400)
        finally:
            os.close(lock)
    if durable:
        return str(directory / "activation/receipt.json")
    read_code_upgrade(directory, state="active")
    return str(directory / "receipt.json")


def check_plan(plan, boot, depth=0, *, strict=False, plan_sha=None, audit_dir=None):
    # strict (apply): a new recovery must be prepared by the current code.
    # Non-strict (historical audit): the approved upgrade lineage is honoured.
    require(plan.get("schema") == SCHEMA and (plan.get("codeHashes") == code_hashes() if strict
                                              else code_lineage_ok(plan.get("codeHashes"))),
            "recovery code/schema changed")
    if plan.get("mode") == CROSS_MODE:
        return check_cross_plan(plan, boot, depth, plan_sha=plan_sha, audit_dir=audit_dir)
    require("mode" not in plan, "unknown recovery mode")
    source_raw = read_bytes(plan["sourcePath"])
    require(Path(plan["sourcePath"]).stat().st_nlink == 1, "hard-linked STOP aliases are not recoverable")
    require(digest(source_raw) == plan["sourceSha256"], "original STOP state changed")
    require(plan.get("registryPath") == registry_path(plan["sourcePath"], plan["sourceSha256"]),
            "recovery reservation path changed")
    source = document(source_raw)
    require(isinstance(source.get("stopped"), str) and source["stopped"], "latched STOP required")
    if "recovery" in source and not sealed_source(plan["sourcePath"], source_raw):
        # Same-boot chained link: the predecessor's full audit chain revalidates,
        # unless it lies inside a sealed epoch (verified byte for byte instead).
        require(depth < MAX_CHAIN, "recovery chain too long")
        validate_successor(plan["sourcePath"], source, depth + 1)
    require(source.get("boot") == boot == plan["boot"], "boot changed: same-boot recovery only")
    require(isinstance(source.get("cursor"), str) and source["cursor"], "original journal anchor required")
    if "format" in plan:
        verify_packaged_evidence(plan, source, audit_dir=audit_dir)
    else:
        raw = legacy_evidence(plan, plan_sha, "evidence")
        require(evidence_bundle(None, plan["sourceSha256"], source["stopped"], manifest=raw)
                == plan["evidenceSha256"], "resolution evidence manifest changed")
    return source_raw, source


def prepare(source_path, evidence_path, successor, *, reader=None, classify=None, boot=None, now=None):
    guard = guard_module()
    reader = reader or guard["journal"]  # inclusive anchor enforced by the existing strict parser
    classify = classify or guard["problem"]
    boot = boot or current_boot()
    source_path, evidence_path, successor = map(absolute, (source_path, evidence_path, successor))
    require(not Path(successor).exists(), "successor directory must be new")
    raw = read_bytes(source_path)
    require(Path(source_path).stat().st_nlink == 1, "hard-linked STOP aliases are not recoverable")
    source = document(raw)
    require(isinstance(source.get("stopped"), str) and source["stopped"], "latched STOP required")
    if "recovery" in source:
        # Same-boot chaining: a latched recovered successor of this boot. Its
        # complete prior audit must validate (load_source), so no earlier STOP,
        # approval or journal interval can be discarded; the new interval from
        # its own cursor is checked below exactly like an original STOP's.
        _, chained = load_source(source_path, 0)
        require(chained == source, "source changed during chain validation")
        check_chain_room(source)
    require(source.get("boot") == boot, "boot changed: same-boot recovery only; no cursor reset")
    require(isinstance(source.get("cursor"), str) and source["cursor"], "original journal anchor required")
    sha = digest(raw)
    evidence_sha = evidence_bundle(evidence_path, sha, source["stopped"])
    entries, end = interval(source, reader, classify)
    require(read_bytes(source_path) == raw, "original STOP changed during review")
    require_available(registry_path(source_path, sha))
    return {
        "schema": SCHEMA, "id": secrets.token_hex(16), "preparedAt": int(time.time() if now is None else now),
        "sourcePath": source_path, "sourceSha256": sha, "boot": boot,
        "registryPath": registry_path(source_path, sha),
        "evidencePath": evidence_path, "evidenceSha256": evidence_sha,
        "successorDirectory": successor, "codeHashes": code_hashes(),
        "reviewedThrough": end, "reviewedEntries": len(entries), "reviewedDigest": digest(encode(entries)),
    }


def approval_check(approval, plan, plan_sha, when):
    require(approval.get("schema") == SCHEMA and approval.get("action") == "approve-recovery",
            "explicit operator approval required")
    require(approval.get("planSha256") == plan_sha, "approval is for a different plan")
    statement = CROSS_APPROVAL_STATEMENT if plan.get("mode") == CROSS_MODE else APPROVAL_STATEMENT
    require(approval.get("statement") == statement and
            isinstance(approval.get("operator"), str) and approval["operator"].strip(),
            "named operator and explicit approval statement required")
    start, end = approval.get("approvedAt"), approval.get("expiresAt")
    require(type(start) is int and type(end) is int and type(plan.get("preparedAt")) is int,
            "integer approval times required")
    require(plan["preparedAt"] <= start <= when < end <= start + 3600 and
            when - plan["preparedAt"] <= 3600, "approval expired, premature, or stale")


@contextlib.contextmanager
def source_lock(source):
    # Same lock as the regular guard. No truncation and no STOP state writes.
    path = path_parts(source)
    with directory_fd(path.parent) as parent:
        own_directory(parent)
        fd = os.open(path.name + ".lock", os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW | os.O_NONBLOCK,
                     0o600, dir_fd=parent)
        try:
            info = os.fstat(fd)
            require(stat.S_ISREG(info.st_mode) and info.st_uid == os.getuid() and not info.st_mode & 0o022
                    and info.st_nlink == 1, "unsafe source lock")
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            yield
        finally:
            os.close(fd)


def write_new(path, data, mode=0o400):
    safe_parent(path)
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, mode)
    try:
        with os.fdopen(os.dup(fd), "wb") as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
    finally:
        os.close(fd)


def apply(plan_path, approval_path, *, reader=None, classify=None, boot=None, now=None, history=None,
          durable_only=False):
    guard = guard_module()
    reader, classify = reader or guard["journal"], classify or guard["problem"]
    boot, now = boot or current_boot(), int(time.time() if now is None else now)
    plan_raw, approval_raw = read_bytes(plan_path), read_bytes(approval_path)
    plan, approval = document(plan_raw), document(approval_raw)
    approval_check(approval, plan, digest(plan_raw), now)
    require(not durable_only or plan.get("format") == DURABLE_FORMAT,
            "prepare a new durable Recovery proposal; legacy records are audit-only")
    if plan.get("mode") == CROSS_MODE:
        with source_lock(plan["sourcePath"]):
            return apply_cross_boot(plan, plan_raw, approval_raw, history=history or JournalHistory(),
                                    classify=classify, boot=boot, now=now)
    with source_lock(plan["sourcePath"]):
        source_raw, source = check_plan(plan, boot, strict=True, plan_sha=digest(plan_raw))
        marker = registry_path(plan["sourcePath"], plan["sourceSha256"])
        require_available(marker)
        entries, end = interval(source, reader, classify)
        count = plan["reviewedEntries"]
        require(type(count) is int and 0 <= count <= len(entries), "approved journal prefix unavailable")
        prefix = entries[:count]
        require((prefix[-1]["__CURSOR"] if prefix else source["cursor"]) == plan["reviewedThrough"]
                and digest(encode(prefix)) == plan["reviewedDigest"], "approved journal prefix changed/missing")
        require(read_bytes(plan["sourcePath"]) == source_raw, "original STOP changed during recovery")
        if "format" in plan:
            return publish(plan, plan_raw, approval_raw, source_raw, marker, end, len(entries),
                           digest(encode(entries)), boot, now, None)
        target = Path(plan["successorDirectory"])
        require(target.is_absolute() and not target.is_symlink(), "invalid successor location")
        safe_parent(target)
        target.mkdir(mode=0o700)  # exclusive: partial failures cannot be retried into this directory
        write_new(target / "original-stop.json", source_raw)
        write_new(target / "plan.json", plan_raw)
        write_new(target / "approval.json", approval_raw)
        receipt = {
            "schema": SCHEMA, "planSha256": digest(plan_raw), "approvalSha256": digest(approval_raw),
            "originalSha256": plan["sourceSha256"], "appliedAt": now, "initialCursor": end,
            "boot": boot, "successorDirectory": str(target), "registryPath": marker,
            "appliedEntries": len(entries), "appliedDigest": digest(encode(entries)),
        }
        receipt_raw = encode(receipt)
        write_new(target / "receipt.json", receipt_raw)
        # Reserve this source exactly once BEFORE publishing a usable state.
        # A crash after reservation leaves a consumed attempt, never an auto-retry.
        write_new(marker, encode({"receiptSha256": digest(receipt_raw), "directory": str(target)}))
        state = {"boot": boot, "cursor": end, "stopped": None,
                 "recovery": {"directory": str(target), "receiptSha256": digest(receipt_raw)}}
        write_new(target / "state.json", encode(state), mode=0o600)
        return str(target / "state.json")


# ---------------------------------------------------------------------------
# Cross-boot recovery
# ---------------------------------------------------------------------------

def cursor_time(cursor):
    fields = dict(part.partition("=")[::2] for part in cursor.split(";"))
    require(re.fullmatch(r"[0-9a-fA-F]{1,16}", fields.get("t", "")), "journal cursor realtime unavailable")
    return int(fields["t"], 16)


def critical_record(entry):
    """Driver/GPU/crash/compositor record: never acknowledgeable outside driver init."""
    guard = guard_module()
    message = entry.get("MESSAGE")
    text = message if isinstance(message, str) else ""
    if guard["display_timing_event"](entry):
        return False
    return bool(guard["KERNEL"].search(text) or guard["DRIVER"].search(text)
                or guard["COMPOSITOR"].search(text) or guard["USER_CRASH"].search(text)
                or entry.get("SYSLOG_IDENTIFIER") == "systemd-coredump")


class JournalHistory:
    """Bounded, streamed read-only journal access for complete boots."""

    def boots(self):
        guard = guard_module()
        text = guard["_journal_output"](["journalctl", "--list-boots", "--no-pager", "-o", "json"])
        boots = json.loads(text, object_pairs_hook=unique_object)
        require(isinstance(boots, list) and boots, "boot inventory unavailable")
        return boots

    def lines(self, boot, anchor=None):
        guard = guard_module()
        command = ["journalctl", "-b", boot, "--no-pager", "-q", "--all", "-o", "json", "--show-cursor"]
        if anchor is not None:
            command += ["--cursor", anchor]
        deadline = time.monotonic() + HISTORY_TIMEOUT
        process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   start_new_session=True, preexec_fn=guard["_journal_process_limits"])
        total, errors, pending = 0, bytearray(), b""
        try:
            with selectors.DefaultSelector() as selector:
                selector.register(process.stdout, selectors.EVENT_READ, "out")
                selector.register(process.stderr, selectors.EVENT_READ, "err")
                while selector.get_map() or process.poll() is None:
                    remaining = deadline - time.monotonic()
                    require(remaining > 0, "journal history query timed out")
                    for key, _ in selector.select(min(remaining, 0.05)):
                        chunk = os.read(key.fileobj.fileno(), 65536)
                        if not chunk:
                            selector.unregister(key.fileobj)
                            continue
                        if key.data == "err":
                            errors.extend(chunk)
                            require(len(errors) <= guard["JOURNAL_STDERR_MAX_BYTES"], "journal stderr exceeds bound")
                            continue
                        total += len(chunk)
                        require(total <= HISTORY_MAX_BYTES, "journal history exceeds bounded size")
                        pending += chunk
                        *complete, pending = pending.split(b"\n")
                        require(len(pending) <= guard["JOURNAL_LINE_MAX_BYTES"], "journal JSON line exceeds bounded size")
                        for line in complete:
                            require(len(line) <= guard["JOURNAL_LINE_MAX_BYTES"], "journal JSON line exceeds bounded size")
                            yield line.decode("utf-8", errors="strict")
            require(not pending, "truncated journal output")
            require(process.returncode == 0, "journal history query failed with exit " + str(process.returncode))
            require(not errors.decode("utf-8", errors="strict").strip(), "journal warning during history read")
        finally:
            if process.poll() is None:
                try:
                    os.killpg(process.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
            process.wait()
            process.stdout.close()
            process.stderr.close()


def finding(entry, boot):
    message = entry.get("MESSAGE")
    return {"boot": boot, "cursor": entry["__CURSOR"], "messageSha256": digest(encode(message)),
            "monotonicUs": int(entry.get("__MONOTONIC_TIMESTAMP", -1)),
            "priority": entry.get("PRIORITY"), "transport": entry.get("_TRANSPORT"),
            "identifier": entry.get("SYSLOG_IDENTIFIER"), "critical": critical_record(entry),
            "excerpt": (message if isinstance(message, str) else "<non-text MESSAGE>")[:240]}


def scan_boot(lines, boot, classify, *, anchor=None, prefix=None):
    """Strictly parse one boot's stream. Gaps are reported, never assumed harmless."""
    guard = guard_module()
    boot = boot.replace("-", "").lower()
    chain, count, gaps, final, stream, sequence = hashlib.sha256(), 0, 0, None, None, None
    kernel_entries, kmsg_lost = 0, 0
    first = last = first_mono = prefix_digest = prefix_cursor = None
    findings, seen, anchored = [], set(), anchor is None
    timing = []
    for line in lines:
        if not line.strip():
            continue
        require(final is None, "journal output after final cursor")
        if line.startswith("-- cursor: "):
            final = line[len("-- cursor: "):]
            continue
        entry = json.loads(line, object_pairs_hook=guard["_journal_object"])
        require(isinstance(entry, dict) and entry, "malformed journal entry")
        # The live guard rejects oversized fields. A historical record cannot
        # be rejected away: it becomes a mandatory, critical review finding,
        # bound by the hash of the complete (line-bounded) record.
        oversize = sorted(k for k, v in entry.items()
                          if guard["_journal_field_size"](v) > guard["JOURNAL_FIELD_MAX_BYTES"])
        for name in ("_TRANSPORT", "PRIORITY", "SYSLOG_IDENTIFIER", "__MONOTONIC_TIMESTAMP"):
            require(name not in entry or isinstance(entry[name], str), "ambiguous journal field " + name)
        cursor = entry.get("__CURSOR")
        require(isinstance(cursor, str) and cursor and cursor not in seen
                and not any(c.isspace() for c in cursor), "invalid or repeated journal cursor")
        seen.add(cursor)
        s, b, i = position(cursor)
        require(b == boot and str(entry.get("_BOOT_ID", "")).replace("-", "").lower() == boot,
                "journal entry boot missing or changed")
        if not anchored:
            require(cursor == anchor, "saved journal cursor unavailable; refusing to skip gap")
            anchored, stream, sequence = True, s, i
            continue
        if stream is not None and (s != stream or i != sequence + 1):
            gaps += 1
        stream, sequence = s, i
        count += 1
        kernel_entries += entry.get("_TRANSPORT") == "kernel"
        message = entry.get("MESSAGE")
        kmsg_lost += isinstance(message, str) and "/dev/kmsg buffer overrun" in message
        if first is None:
            first, first_mono = cursor, int(entry.get("__MONOTONIC_TIMESTAMP", "-1"))
        last = cursor
        chain.update(hashlib.sha256(encode(entry)).digest())
        if prefix is not None and count == prefix:
            prefix_digest, prefix_cursor = chain.hexdigest(), cursor
        if guard["display_timing_event"](entry):
            timing.append(int(entry.get("__REALTIME_TIMESTAMP", "0")) / 1e6)
        if oversize or classify(entry) or guard["display_timing_event"](entry):
            require(len(findings) < HISTORY_MAX_FINDINGS, "too many history findings to review")
            item = finding(entry, boot)
            if oversize:
                item.update(critical=True, oversizeFields=oversize, recordSha256=digest(encode(entry)))
            findings.append(item)
    require(anchored, "saved journal cursor unavailable; refusing to skip gap")
    require(final is not None and final == (last or anchor), "journal final cursor missing or inconsistent")
    return {"boot": boot, "entries": count, "first": first, "last": last, "firstMonotonicUs": first_mono,
            "sequenceGaps": gaps, "kernelEntries": kernel_entries, "kmsgLost": kmsg_lost,
            "digest": chain.hexdigest(), "findings": findings,
            "displayTimingBurst": guard["display_timing_burst"](timing),
            "prefixDigest": prefix_digest, "prefixCursor": prefix_cursor}


def boot_inventory(history, current):
    boots = history.boots()
    result = []
    for item in boots:
        require(isinstance(item, dict) and isinstance(item.get("boot_id"), str)
                and re.fullmatch(r"[0-9a-f]{32}", item["boot_id"])
                and type(item.get("first_entry")) is int and type(item.get("last_entry")) is int
                and item["first_entry"] <= item["last_entry"], "invalid boot inventory record")
        result.append(item)
    ids = [b["boot_id"] for b in result]
    require(len(set(ids)) == len(ids), "duplicate boot in inventory")
    require(all(a["last_entry"] < b["first_entry"] for a, b in zip(result, result[1:])), "boot inventory out of order")
    require(ids[-1] == current, "current boot is not the newest journal boot")
    return result


def history_review(source, current, classify, history, prefix=None):
    """Complete read-only account from the STOP anchor to now, with explicit gaps."""
    source_boot = source["boot"].replace("-", "").lower()
    current = current.replace("-", "").lower()
    require(source_boot != current, "same boot: use the same-boot recovery path")
    stop_time = cursor_time(source["cursor"])
    inventory = boot_inventory(history, current)
    ids = [b["boot_id"] for b in inventory]
    gaps, summaries = [], []
    for item in inventory:
        if item["boot_id"] != source_boot and item["first_entry"] <= stop_time <= item["last_entry"]:
            raise RuntimeError("STOP time lies inside another boot; inventory inconsistent")
    relevant = [b for b in inventory if b["boot_id"] == source_boot or b["first_entry"] > stop_time]
    require(relevant and relevant[-1]["boot_id"] == current, "no journal boots after the STOP")
    if source_boot not in ids:
        gaps.append({"kind": "source-boot-not-retained", "boot": source_boot, "fromRealtimeUs": stop_time,
                     "toRealtimeUs": relevant[0]["first_entry"]})
    previous = None
    for item in relevant:
        boot = item["boot_id"]
        is_current, anchor = boot == current, source["cursor"] if boot == source_boot else None
        # The source boot is retained but journald rotated away its start,
        # anchor included: every retained record of it is newer than the
        # STOP. Records from the STOP to the first retained one are gone and
        # recorded as unverifiable, like a source boot not retained at all;
        # the retained rest is scanned in full. A missing anchor while older
        # records of that boot are still retained stays refused (scan_boot):
        # that is a skipped or forged anchor, not rotation.
        source_anchor_rotated = boot == source_boot and item["first_entry"] > stop_time
        if source_anchor_rotated:
            anchor = None
            gaps.append({"kind": "source-anchor-not-retained", "boot": source_boot, "fromRealtimeUs": stop_time,
                         "toRealtimeUs": item["first_entry"]})
        summary = scan_boot(history.lines(boot, anchor), boot, classify, anchor=anchor,
                            prefix=prefix if is_current else None)
        if is_current:
            require(summary["entries"] > 0 and summary["sequenceGaps"] == 0,
                    "current boot journal is not one contiguous stream")
            require(0 <= summary["firstMonotonicUs"] <= BOOT_START_MAX_US,
                    "current boot journal does not start at boot; earlier records unavailable")
            late = [f for f in summary["findings"] if f["critical"] and f["monotonicUs"] > DRIVER_INIT_WINDOW_US]
            require(not late, "runtime driver/GPU/crash record in current boot; recovery refused: "
                    + (late[0]["excerpt"] if late else ""))
            require(not summary["displayTimingBurst"],
                    "repeated i915 display timing failures in current boot; recovery refused")
        if is_current:
            require(summary["kmsgLost"] == 0, "kernel messages lost in current boot; completeness unproven")
            require(summary["kernelEntries"] > 0, "current boot has no kernel records; completeness unproven")
        if summary["sequenceGaps"]:
            gaps.append({"kind": "in-boot-sequence-gap", "boot": boot, "count": summary["sequenceGaps"]})
        if not is_current and anchor is None and not source_anchor_rotated and \
                not (0 <= summary["firstMonotonicUs"] <= BOOT_START_MAX_US):
            gaps.append({"kind": "prior-boot-start-not-retained", "boot": boot,
                         "firstMonotonicUs": summary["firstMonotonicUs"]})
        if not is_current and summary["entries"] and not summary["kernelEntries"]:
            gaps.append({"kind": "no-kernel-records", "boot": boot})
        if summary["kmsgLost"]:
            gaps.append({"kind": "kernel-messages-lost", "boot": boot, "count": summary["kmsgLost"]})
        if previous is not None and summary["first"] is not None:
            ps, _, pi = position(previous)
            ns, _, ni = position(summary["first"])
            if not (ps == ns and ni == pi + 1):
                gaps.append({"kind": "unlinked-boot-boundary", "after": boot})
        elif previous is None and boot == source_boot and not source_anchor_rotated and summary["first"] is not None:
            ps, _, pi = position(source["cursor"])
            ns, _, ni = position(summary["first"])
            if not (ps == ns and ni == pi + 1):
                gaps.append({"kind": "anchor-not-linked", "boot": boot})
        previous = summary["last"] or previous or (source["cursor"] if boot == source_boot else None)
        summaries.append(summary)
    return summaries, gaps


def review_bundle(path, source_sha, findings, snapshot, *, manifest=None, reader=None):
    """Operator/assessor review of every exact finding. Not a pattern whitelist."""
    reader = read_bytes if reader is None else reader
    raw = reader(path) if manifest is None else manifest
    review = document(raw)
    require(review.get("schema") == SCHEMA and review.get("kind") == REVIEW_KIND, "boot-history review required")
    require(review.get("sourceStateSha256") == source_sha, "review is for a different STOP")
    records = review.get("records")
    require(isinstance(records, list) and len(records) <= HISTORY_MAX_FINDINGS, "invalid review records")
    reviewed = set()
    for record in records:
        require(isinstance(record, dict) and set(record) == {"boot", "cursor", "messageSha256", "assessment"},
                "invalid review record")
        require(isinstance(record["assessment"], str) and len(record["assessment"].strip()) >= 10,
                "each record needs a written assessment")
        key = (record["boot"], record["cursor"], record["messageSha256"])
        require(key not in reviewed, "duplicate review record")
        reviewed.add(key)
    expected = {(f["boot"], f["cursor"], f["messageSha256"]) for f in findings}
    require(reviewed == expected, "review does not cover exactly the current history findings "
            "(missing %d, extra %d)" % (len(expected - reviewed), len(reviewed - expected)))
    files = review.get("files")
    require(isinstance(files, list) and 1 <= len(files) <= 64, "bounded review evidence files required")
    seen = set()
    for item in files:
        require(isinstance(item, dict) and set(item) == {"path", "sha256"}, "invalid review file record")
        require(isinstance(item["path"], str) and Path(item["path"]).is_absolute() and item["path"] not in seen,
                "absolute unique review evidence path required")
        seen.add(item["path"])
        require(snapshot.get(item["path"]) == item["sha256"], "review evidence file is not in the bound snapshot")
        require(digest(reader(item["path"])) == item["sha256"], "review evidence changed")
    return digest(raw)


def initialize_store():
    """The caller provisions the private parent; never create a store on tmpfs."""
    path = path_parts(STORE_ROOT)
    with directory_fd(path.parent) as parent:
        own_directory(parent, private=True)
        filesystem, options = filesystem_for_fd(parent)
        require(filesystem in PERSISTENT_FILESYSTEMS and "rw" in options, "unsupported store filesystem")
        os.mkdir(path.name, 0o700, dir_fd=parent)
        os.fsync(parent)
    with store_directory() as root:
        for name in ("packages", "plans", "sessions", "compat", "upgrades", "journal"):
            os.mkdir(name, 0o700, dir_fd=root)
        os.fsync(root)


def load_package(parent, name, expected, *, max_files=MAX_SNAPSHOT_FILES + 4):
    def read(fd):
        index = read_member(fd, "INDEX.json", immutable=True)
        require(digest(index) == expected, "package index hash mismatch")
        parsed = document(index)
        require(set(parsed) == {"format", "files"} and parsed["format"] == DURABLE_FORMAT
                and isinstance(parsed["files"], list) and 1 <= len(parsed["files"]) <= max_files,
                "invalid package index")
        files, labels, total = {}, {}, 0
        for item in parsed["files"]:
            require(isinstance(item, dict) and set(item) == {"name", "label", "sha256", "size"},
                    "invalid package member")
            key = safe_name(item["name"])
            label = item["label"]
            require(key != "INDEX.json" and key not in files
                    and isinstance(label, str) and label not in labels
                    and type(item["size"]) is int and 0 <= item["size"] <= MAX_FILE,
                    "duplicate or invalid package member")
            raw = read_member(fd, key, immutable=True, limit=item["size"])
            total += len(raw)
            require(len(raw) == item["size"] and digest(raw) == item["sha256"] and total <= MAX_PACKAGE_BYTES,
                    "package member hash, size or total bound mismatch")
            files[key] = raw
            labels[label] = key
        require(set(os.listdir(fd)) == set(files) | {"INDEX.json"}, "unexpected package entries")
        return files, labels, index

    fd = os.open(safe_name(name), os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW, dir_fd=parent)
    try:
        own_directory(fd, private=True)
        require(mount_id_for_fd(fd) == mount_id_for_fd(parent), "package mount changed")
        return read(fd)
    finally:
        os.close(fd)


def write_package(parent, package_id, contents, *, max_files=MAX_SNAPSHOT_FILES + 4):
    index = encode({"format": DURABLE_FORMAT, "files": [
        {"name": name, "label": label, "sha256": digest(raw), "size": len(raw)}
        for name, label, raw in contents]})
    require(1 <= len(contents) <= max_files and len(index) <= MAX_FILE
            and sum(len(raw) for _, _, raw in contents) <= MAX_PACKAGE_BYTES,
            "package size exceeds bound")
    files = [(name, raw, 0o400) for name, _, raw in contents]
    publish_directory(parent, package_id, files + [("INDEX.json", index, 0o400)])
    checksum = digest(index)
    load_package(parent, package_id, checksum, max_files=max_files)
    return checksum


def durable_plan(plan):
    """Import the reviewed evidence bytes once. Old paths become opaque labels."""
    durable = dict(plan)
    resolution = read_bytes(plan["evidencePath"])
    require(digest(resolution) == plan["evidenceSha256"], "resolution changed during import")
    contents = [("resolution.json", "resolution", resolution)]
    if plan.get("mode") == CROSS_MODE:
        review = read_bytes(plan["reviewPath"])
        require(digest(review) == plan["reviewSha256"], "review changed during import")
        contents.append(("review.json", "review", review))
        snapshot_sha, expected_assets = snapshot_manifest(plan["snapshotPath"])
        require(snapshot_sha == plan["snapshotSha256"], "snapshot changed during import")
    else:
        expected_assets = {item["path"]: item["sha256"] for item in document(resolution)["files"]}
    total = sum(len(raw) for _, _, raw in contents)
    for index, (label, expected) in enumerate(expected_assets.items()):
        raw = read_bytes(label)
        total += len(raw)
        require(digest(raw) == expected and total <= MAX_PACKAGE_BYTES, "attachment changed or package too large")
        contents.append((f"asset-{index:03d}", "asset:" + label, raw))
    require(Path(plan["successorDirectory"]) == STORE_ROOT / "sessions" / safe_name(plan["id"]),
            "durable successor is outside its reserved store path")
    with store_directory("packages") as parent:
        durable["packageSha256"] = write_package(parent, plan["id"], contents)
    durable["format"] = DURABLE_FORMAT
    for key in ("evidencePath", "reviewPath", "snapshotPath", "snapshotSha256"):
        durable.pop(key, None)
    return durable


def prepare_durable(source, evidence, review=None, snapshot=None, **checks):
    case = secrets.token_hex(16)
    target = STORE_ROOT / "sessions" / case
    if review is None:
        plan = prepare(source, evidence, target, **checks)
    else:
        plan = prepare_cross_boot(source, evidence, review, target, snapshot, **checks)
    plan["id"] = case
    plan = durable_plan(plan)
    raw = encode(plan)
    path = STORE_ROOT / "plans" / (case + ".json")
    with store_directory("plans"):
        publish_file(path, raw)
    return path, digest(raw)


def verify_packaged_evidence(plan, source, findings=None, *, audit_dir=None):
    require(plan["format"] == DURABLE_FORMAT and _is_sha(plan["packageSha256"]), "unknown package format")
    require(Path(plan["successorDirectory"]) == STORE_ROOT / "sessions" / safe_name(plan["id"]),
            "durable successor path changed")
    if audit_dir is None:
        with store_directory("packages") as parent:
            files, labels, _ = load_package(parent, plan["id"], plan["packageSha256"])
    else:
        require(audit_dir == STORE_ROOT / "sessions" / plan["id"], "durable audit directory changed")
        with store_directory("sessions") as parent:
            fd = os.open(plan["id"], os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW, dir_fd=parent)
            try:
                own_directory(fd, private=True)
                require(mount_id_for_fd(fd) == mount_id_for_fd(parent), "durable session crosses mount")
                files, labels, _ = load_package(fd, "evidence", plan["packageSha256"])
            finally:
                os.close(fd)
    require(labels.get("resolution") == "resolution.json", "resolution missing from package")
    assets = {label[6:]: files[name] for label, name in labels.items() if label.startswith("asset:")}
    payloads = {label: digest(raw) for label, raw in assets.items()}

    def lookup(label):
        require(label in assets, "attachment missing from package")
        return assets[label]

    require(evidence_bundle(None, plan["sourceSha256"], source["stopped"], payloads,
                            manifest=files["resolution.json"], reader=lookup) == plan["evidenceSha256"],
            "packaged resolution changed")
    if findings is not None:
        require(labels.get("review") == "review.json", "review missing from package")
        require(review_bundle(None, plan["sourceSha256"], findings, payloads,
                              manifest=files["review.json"], reader=lookup) == plan["reviewSha256"],
                "packaged review changed")


def compat_record(plan_sha, plan, roles, prepared):
    require(_is_sha(plan_sha) and "format" not in plan, "compatibility requires a legacy plan")
    require(isinstance(roles, list) and roles and len(set(roles)) == len(roles)
            and set(roles) <= {"evidence", "review"}, "unexpected compatibility role")
    bound = {}
    for role in roles:
        path = path_parts(plan[role + "Path"])
        require(path.is_relative_to("/tmp") and _is_sha(plan[role + "Sha256"]), "unsupported legacy artifact")
        bound[role] = {"path": str(path), "sha256": plan[role + "Sha256"]}
    return {"schema": SCHEMA, "planSha256": plan_sha, "preparedAt": prepared, "roles": bound}


def validate_compat(record_raw, approval_raw, activated):
    record, approval = document(record_raw), document(approval_raw)
    require(set(approval) == {"schema", "action", "compatSha256", "operator", "statement", "approvedAt", "expiresAt"}
            and approval["schema"] == SCHEMA and approval["action"] == "approve-legacy-evidence"
            and approval["compatSha256"] == digest(record_raw) and approval["statement"] == COMPAT_STATEMENT
            and isinstance(approval["operator"], str) and approval["operator"].strip(), "invalid compatibility approval")
    start, expires = approval["approvedAt"], approval["expiresAt"]
    prepared = record["preparedAt"]
    require(all(type(x) is int for x in (start, expires, prepared, activated))
            and prepared <= start <= activated < expires <= start + 3600
            and activated - prepared <= 3600, "expired or premature compatibility approval")
    return record


def prepare_compat(plan_path, roles, out):
    plan_raw = read_bytes(plan_path)
    record = compat_record(digest(plan_raw), document(plan_raw), roles, int(time.time()))
    raw = encode(record)
    publish_file(out, raw)
    return digest(raw)


def install_compat(plan_path, record_path, approval_path, inputs):
    plan_raw = read_bytes(plan_path)
    plan_sha = digest(plan_raw)
    record_raw, approval_raw = read_bytes(record_path), read_bytes(approval_path)
    now = int(time.time())
    record = validate_compat(record_raw, approval_raw, now)
    require(record == compat_record(plan_sha, document(plan_raw), sorted(inputs), record["preparedAt"]),
            "compatibility record does not match exact legacy plan and input roles")
    files = [("record.json", record_raw, 0o400), ("approval.json", approval_raw, 0o400)]
    for role, path in inputs.items():
        raw = read_bytes(path)
        require(digest(raw) == record["roles"][role]["sha256"], "legacy backup hash mismatch")
        files.append((role + ".json", raw, 0o400))
    receipt = encode({"recordSha256": digest(record_raw), "approvalSha256": digest(approval_raw), "activated": now})
    intent = encode(compat_intent(plan_sha, receipt))
    intent_path = STORE_ROOT / "compat" / (plan_sha + ".intent")
    with store_directory("compat") as fd:
        require(absent_fence(intent_path)
                and not {plan_sha, plan_sha + ".commit"} & set(os.listdir(fd)),
                "compatibility publication already exists or is incomplete")
        publish_file(intent_path, intent)
        publish_directory(fd, plan_sha, files + [("receipt.json", receipt, 0o400)])
        commit_publication(fd, plan_sha + ".commit", intent)


def compat_intent(plan_sha, receipt):
    return {"planSha256": plan_sha, "receiptSha256": digest(receipt)}


def legacy_evidence(plan, plan_sha, role):
    original = plan[role + "Path"]
    expected = plan[role + "Sha256"]
    try:
        raw = read_bytes(original)
    except FileNotFoundError:
        if not _is_sha(plan_sha) or not Path(original).is_relative_to("/tmp"):
            raise
        with store_directory("compat") as parent:
            fd = os.open(plan_sha, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW, dir_fd=parent)
            try:
                own_directory(fd, private=True)
                require(mount_id_for_fd(fd) == mount_id_for_fd(parent), "compatibility mount changed")
                record_raw = read_member(fd, "record.json", immutable=True)
                approval_raw = read_member(fd, "approval.json", immutable=True)
                receipt_raw = read_member(fd, "receipt.json", immutable=True)
                receipt = document(receipt_raw)
                intent_raw = read_member(parent, plan_sha + ".intent", immutable=True)
                require(document(intent_raw) == compat_intent(plan_sha, receipt_raw), "compatibility intent changed")
                require_committed(parent, plan_sha + ".commit", intent_raw, "incomplete compatibility publication")
                require(set(receipt) == {"recordSha256", "approvalSha256", "activated"}
                        and receipt["recordSha256"] == digest(record_raw)
                        and receipt["approvalSha256"] == digest(approval_raw), "compatibility receipt changed")
                record = validate_compat(record_raw, approval_raw, receipt["activated"])
                require(record == compat_record(plan_sha, plan, list(record["roles"]), record["preparedAt"])
                        and role in record["roles"], "compatibility binding changed")
                require(set(os.listdir(fd)) == {"record.json", "approval.json", "receipt.json"}
                        | {key + ".json" for key in record["roles"]}, "unexpected compatibility package member")
                for key, item in record["roles"].items():
                    member = read_member(fd, key + ".json", immutable=True)
                    require(digest(member) == item["sha256"], "compatibility copy hash mismatch")
                    if key == role:
                        raw = member
            finally:
                os.close(fd)
        # A concurrent restoration at the original path must still match.
        try:
            raw = read_bytes(original)
        except FileNotFoundError:
            pass
    require(digest(raw) == expected, "legacy evidence manifest changed: hash mismatch")
    return raw


def archive_journal(boot, history=None):
    require(isinstance(boot, str) and re.fullmatch(r"[0-9a-f]{32}", boot), "invalid journal boot ID")
    history = JournalHistory() if history is None else history
    contents = []
    next_chunk = bytearray()
    total = 0

    def capture():
        nonlocal total
        for line in history.lines(boot):
            raw = (line + "\n").encode()
            total += len(raw)
            require(total <= MAX_PACKAGE_BYTES - MAX_FILE, "journal archive exceeds package bound")
            if len(next_chunk) + len(raw) > MAX_FILE:
                name = f"journal-{len(contents):03d}.jsonl"
                contents.append((name, name, bytes(next_chunk)))
                next_chunk.clear()
            next_chunk.extend(raw)
            yield line

    summary = scan_boot(capture(), boot, guard_module()["problem"])
    if next_chunk:
        name = f"journal-{len(contents):03d}.jsonl"
        contents.append((name, name, bytes(next_chunk)))
    require(summary["entries"] > 0, "journal archive has no records")
    # An archive is evidence only. It never substitutes for a live apply scan.
    contents.append(("summary.json", "summary", encode(summary)))
    name = boot + "-" + summary["digest"][:20]
    with store_directory("journal") as parent:
        checksum = write_package(parent, name, contents)
    return STORE_ROOT / "journal" / name, checksum


def verify_journal_archive(path, checksum):
    path = path_parts(path)
    with directory_fd(path.parent) as fd:
        own_directory(fd)
        files, labels, _ = load_package(fd, path.name, checksum)
    summary = document(files["summary.json"])
    require(labels.get("summary") == "summary.json", "missing archive summary")

    def lines():
        for name in sorted(files.keys() - {"summary.json"}):
            require(name.startswith("journal-") and files[name].endswith(b"\n"), "invalid journal archive chunk")
            for line in files[name][:-1].split(b"\n"):
                yield line.decode("utf-8", "strict")

    require(scan_boot(lines(), summary["boot"], guard_module()["problem"]) == summary,
            "journal archive summary mismatch")
    return summary


def backup_chain(state_path, output):
    state_path, output = path_parts(state_path), path_parts(output)
    state_raw = read_bytes(state_path)
    validate_successor(state_path, document(state_raw))
    contents = {}
    total = 0

    def add(path, raw=None):
        nonlocal total
        key = str(path)
        raw = read_bytes(path) if raw is None else raw
        if key in contents:
            require(contents[key] == raw, "backup source changed")
        else:
            total += len(raw)
            require(total <= MAX_PACKAGE_BYTES and len(contents) < 4096, "backup exceeds bound")
            contents[key] = raw
        return raw

    def add_outcome(path):
        path, name = transaction_names(path)
        intent = path.with_name(name)
        if not os.path.lexists(intent):
            return
        intent_raw = add(intent)
        add(path)
        for proof in (path.with_name(path.name + ".observed"),
                      path.with_name(operator_result_name(path.name, intent_raw))):
            if os.path.lexists(proof):
                add(proof)

    cursor = state_path
    while True:
        state = document(add(cursor))
        add_outcome(checkpoint_paths(cursor)[1])
        if "recovery" not in state:
            break
        case = cursor.parent
        raw_plan = add(case / "plan.json")
        plan = document(raw_plan)
        for name in ("approval.json", "receipt.json", "original-stop.json"):
            add(case / name)
        add(plan["registryPath"])
        if "format" in plan:
            add_outcome(plan["registryPath"] + ".commit")
            with directory_fd(case) as fd:
                files, _, index = load_package(fd, "evidence", plan["packageSha256"])
            add(case / "evidence/INDEX.json", index)
            for name, raw in files.items():
                add(case / "evidence" / name, raw)
        else:
            resolution = legacy_evidence(plan, digest(raw_plan), "evidence")
            add(plan["evidencePath"], resolution)
            asset_paths = [item["path"] for item in document(resolution)["files"]]
            if plan.get("mode") == CROSS_MODE:
                add(plan["reviewPath"], legacy_evidence(plan, digest(raw_plan), "review"))
                _, snapshot = snapshot_manifest(plan["snapshotPath"])
                add(plan["snapshotPath"])
                asset_paths += list(snapshot)
            for name in set(asset_paths):
                add(name)
            for name in ("record.json", "approval.json", "receipt.json", "evidence.json", "review.json"):
                path = STORE_ROOT / "compat" / digest(raw_plan) / name
                if os.path.lexists(path):
                    add(path)
            add_outcome(STORE_ROOT / "compat" / (digest(raw_plan) + ".commit"))
        cursor = Path(plan["sourcePath"])

    for directory in _upgrade_directories():
        try:
            upgrade, _, _, _ = read_code_upgrade(directory, state="active")
        except (OSError, RuntimeError, ValueError, KeyError, TypeError):
            continue
        for name in ("upgrade.json", "diff.txt", *("archive/" + name for name in CODE_FILES)):
            add(directory / name)
        if upgrade["reviewSha256"] is not None:
            add(directory / "review.md")
        activation = directory / "activation" if directory.parent == STORE_ROOT / "upgrades" else directory
        if activation != directory:
            add_outcome(directory / ".activation-commit")
        for name in ("approval.json", "receipt.json"):
            add(activation / name)
    if os.path.lexists(STORE_ROOT):
        with store_directory("journal") as parent:
            for name in sorted(item for item in os.listdir(parent) if not item.startswith(".")):
                path = STORE_ROOT / "journal" / name
                raw = read_bytes(path / "INDEX.json")
                verify_journal_archive(path, digest(raw))
                files, _, _ = load_package(parent, name, digest(raw))
                add(path / "INDEX.json", raw)
                for member, payload in files.items():
                    add(path / member, payload)

    require(read_bytes(state_path) == state_raw, "guard advanced during backup")
    validate_successor(state_path, document(state_raw))
    records = [(f"artifact-{i:04d}", path, raw) for i, (path, raw) in enumerate(contents.items())]
    with directory_fd(output.parent) as parent:
        own_directory(parent)
        require(filesystem_for_fd(parent)[0] in PERSISTENT_FILESYSTEMS, "backup destination is not persistent")
        return write_package(parent, output.name, records, max_files=4096)


def stage_backup(backup, checksum, output):
    """Produce a private offline copy. Labels never become write destinations."""
    backup, output = path_parts(backup), path_parts(output)
    require(_is_sha(checksum), "backup checksum required")
    with directory_fd(backup.parent) as parent:
        own_directory(parent)
        files, labels, index = load_package(parent, backup.name, checksum, max_files=4096)
    tree = {}
    for label, member in labels.items():
        path = Path(label)
        require(path.anchor == "/" and len(path.parts) > 1 and ".." not in path.parts,
                "invalid archived path label")
        branch = tree
        for part in path.parts[1:-1]:
            branch = branch.setdefault(part, {})
            require(isinstance(branch, dict), "archived path conflicts with a file")
        require(path.name not in branch, "archived paths conflict")
        branch[path.name] = files[member]

    def restore_tree(fd, branch):
        for name, item in branch.items():
            if isinstance(item, dict):
                os.mkdir(name, 0o700, dir_fd=fd)
                child = os.open(name, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW, dir_fd=fd)
                try:
                    restore_tree(child, item)
                finally:
                    os.close(child)
            else:
                write_member(fd, name, item)
                require(read_member(fd, name, immutable=True) == item, "restored byte check failed")
        os.fsync(fd)

    with directory_fd(output.parent) as parent:
        own_directory(parent)
        require(filesystem_for_fd(parent)[0] in PERSISTENT_FILESYSTEMS, "restore staging is not persistent")
        name = safe_name(output.name)
        temporary = ".pending-" + name + "-" + secrets.token_hex(8)
        os.mkdir(temporary, 0o700, dir_fd=parent)
        stage = os.open(temporary, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW, dir_fd=parent)
        try:
            # All paths are reconstructed beneath this new descriptor.
            restore_tree(stage, {"original-paths": tree, "INDEX.json": index})
            rename_exclusive(parent, temporary, name)
            os.fsync(parent)
        finally:
            os.close(stage)


def history_record(summaries, gaps, current):
    prior = [dict((k, v) for k, v in s.items() if k not in ("prefixDigest", "prefixCursor", "findings"))
             | {"findings": s["findings"]} for s in summaries if s["boot"] != current]
    return {"priorBoots": prior, "gaps": gaps}


def chain_links(source):
    """Read-only: successor links already behind a source state (0 for an original STOP).

    Links are counted within the current epoch: the walk stops after the base of the
    newest sealed epoch (the base itself counts; everything before it is sealed)."""
    bases = sealed_index()["bases"]
    links, state = 0, source
    while "recovery" in state:
        links += 1
        require(links <= MAX_CHAIN, "recovery chain too long")
        reference = state["recovery"]
        require(isinstance(reference, dict) and isinstance(reference.get("directory"), str),
                "invalid recovery reference")
        if reference["directory"] in bases:
            break
        state = document(read_bytes(Path(reference["directory"]) / "original-stop.json"))
    return links


def check_chain_room(source):
    """A new recovery adds one link; the result must stay within what the guard follows."""
    limit = min(MAX_CHAIN, guard_module()["RECOVERY_CHAIN_LINKS_MAX"])
    require(chain_links(source) + 1 <= limit,
            "the recovered chain would exceed the health guard's limit of %d links; recovery refused" % limit)


# ---------------------------------------------------------------------------
# Sealed epoch checkpoints (2026-11-29, design: recovery-chain-continuity-design.md)
# ---------------------------------------------------------------------------
# An epoch is a run of at most MAX_CHAIN recovery links. A checkpoint seals a
# complete, validated epoch that ends in a healthy (not stopped) head: it lists
# the SHA-256 of every file of every sealed link (STOPs, plans, approvals,
# receipts, reservations, intents, commits, evidence) and of the root STOP and
# its siblings. After an operator-approved, COMMITTED publication the guard and
# the recursive audit treat a sealed link as verified by those bytes instead of
# replaying its plan, so the next epoch again has MAX_CHAIN links. Nothing is
# deleted or rewritten; a missing or changed sealed byte fails closed. Only the
# head's volatile guard files (state.json and its checkpoint generation) are not
# sealed: the head keeps being validated by the normal successor audit.

EPOCH_SCHEMA = "dalinira-health-epoch-checkpoint-v1"
EPOCH_STATEMENT = ("I reviewed the complete recovery chain, its sealed backup and the healthy head; "
                   "authorize this one epoch checkpoint.")
MAX_EPOCHS = 8
EPOCH_VOLATILE = frozenset({"state.json", "checkpoint.intent", "checkpoint.commit", "checkpoint.commit.observed"})
EPOCH_RECORD_FIELDS = {"schema", "action", "id", "number", "preparedAt", "boot", "root", "previous", "head",
                       "links", "exactDirectories", "files", "backupSha256", "codeHashes",
                       "journalReviewedThrough", "journalReviewedEntries"}
_SEALED_SCOPE = None  # one sealed_index() per top-level validate_successor call


def _is_lock(name):
    return name.endswith(".lock")


def _normal(path):
    return os.path.normpath(os.path.abspath(str(path)))


def epoch_marker(root_path, number, root_sha):
    root = Path(_normal(root_path))
    return str(root.with_name("%s.epoch-%d-%s.json" % (root.name, number, root_sha)))


def _plain_file_sha(path):
    info = os.lstat(path)
    require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1, "sealed file is not a plain file: " + str(path))
    return digest(read_bytes(path))


def _tree_files(directory, skip=frozenset()):
    """Every regular file below directory, without lock files and without `skip`
    names directly in it. Symlinks, hard links and special files refuse."""
    directory = Path(directory)
    out = {}
    for root, dirs, files in os.walk(directory, followlinks=False):
        for name in dirs:
            require(not os.path.islink(os.path.join(root, name)), "symlink inside sealed directory")
        for name in files:
            path = Path(root) / name
            if _is_lock(name) or (path.parent == directory and name in skip):
                continue
            out[str(path)] = _plain_file_sha(path)
    return out


def _root_files(root_path):
    """The root STOP and its siblings (reservation, transaction files), not epoch markers."""
    root = Path(_normal(root_path))
    out = {str(root): _plain_file_sha(root)}
    for name in sorted(os.listdir(root.parent)):
        rest = name[len(root.name):]
        if name.startswith(root.name + ".") and not rest.startswith(".epoch-") and not _is_lock(name):
            out[str(root.parent / name)] = _plain_file_sha(root.parent / name)
    return out


def _epoch_links(head_path, previous_base):
    """Link directories from the head back to the root STOP, or back to and including
    the previous epoch base. Returns (directories head first, path where the walk ended)."""
    links, path = [], Path(head_path)
    state = document(read_bytes(path))
    while "recovery" in state:
        reference = state["recovery"]
        require(isinstance(reference, dict) and isinstance(reference.get("directory"), str),
                "invalid recovery reference")
        directory = reference["directory"]
        require(_normal(Path(directory) / "state.json") == _normal(path), "successor state moved")
        links.append(directory)
        require(len(links) <= MAX_CHAIN, "recovery chain too long")
        if directory == previous_base:
            break
        plan = document(read_bytes(Path(directory) / "plan.json"))
        path = Path(plan["sourcePath"])
        state = document(read_bytes(path))
    return links, _normal(path)


def epoch_approval_check(approval, record, record_sha, when):
    require(isinstance(approval, dict) and set(approval) == {"schema", "action", "checkpointSha256", "operator",
                                                             "statement", "approvedAt", "expiresAt"},
            "invalid epoch checkpoint approval")
    require(approval["schema"] == SCHEMA and approval["action"] == "approve-epoch-checkpoint",
            "explicit operator epoch checkpoint approval required")
    require(approval["checkpointSha256"] == record_sha, "approval is for a different epoch checkpoint")
    require(approval["statement"] == EPOCH_STATEMENT and isinstance(approval["operator"], str)
            and approval["operator"].strip(), "named operator and explicit epoch statement required")
    start, end = approval["approvedAt"], approval["expiresAt"]
    require(type(start) is int and type(end) is int and type(when) is int and type(record["preparedAt"]) is int,
            "integer approval times required")
    require(record["preparedAt"] <= start <= when < end <= start + 3600 and when - record["preparedAt"] <= 3600,
            "epoch checkpoint approval expired, premature, or stale")


def verify_epoch_record(record):
    """Read-only: every sealed byte is still exactly as approved."""
    require(isinstance(record, dict) and set(record) == EPOCH_RECORD_FIELDS and record["schema"] == EPOCH_SCHEMA
            and record["action"] == "epoch-checkpoint", "invalid epoch checkpoint record")
    require(type(record["number"]) is int and 1 <= record["number"] <= MAX_EPOCHS, "invalid epoch number")
    require(isinstance(record["id"], str) and re.fullmatch(r"[0-9a-f]{32}", record["id"]), "invalid epoch id")
    require(record["previous"] is None if record["number"] == 1 else _is_sha(record["previous"]),
            "invalid previous epoch reference")
    require(isinstance(record["files"], dict) and record["files"]
            and all(isinstance(k, str) and _is_sha(v) for k, v in record["files"].items()), "invalid sealed file list")
    require(_is_sha(record["backupSha256"]) and _hash_map(record["codeHashes"]), "invalid epoch bindings")
    require(isinstance(record["journalReviewedThrough"], str) and record["journalReviewedThrough"]
            and type(record["journalReviewedEntries"]) is int and record["journalReviewedEntries"] >= 0,
            "invalid epoch journal review")
    root = record["root"]
    require(isinstance(root, dict) and set(root) == {"path", "sha256"} and _is_sha(root["sha256"]), "invalid root")
    head = record["head"]
    require(isinstance(head, dict) and set(head) == {"directory", "receiptSha256", "cursor"}
            and _is_sha(head["receiptSha256"]), "invalid epoch head")
    links = record["links"]
    require(isinstance(links, list) and 1 <= len(links) <= MAX_CHAIN and links[0] == head["directory"]
            and len(set(links)) == len(links), "invalid epoch links")
    require(record["exactDirectories"] == sorted(links[1:]), "invalid exact directory set")
    for path, sha in record["files"].items():
        try:
            actual = _plain_file_sha(path)
        except FileNotFoundError:
            actual = None
        require(actual == sha, "sealed recovery history changed or missing: " + path)
    for directory in record["exactDirectories"]:
        listed = {p for p in record["files"] if Path(p).is_relative_to(directory)}
        require(set(_tree_files(directory)) == listed, "sealed directory gained or lost files: " + directory)
    receipt = Path(head["directory"]) / "receipt.json"
    require(record["files"].get(str(receipt)) == head["receiptSha256"], "sealed head receipt mismatch")
    require(record["files"].get(_normal(root["path"])) == root["sha256"] if record["number"] == 1
            else True, "sealed root STOP mismatch")


def _epoch_entries():
    """Applied epoch checkpoints in the store, unverified: (record, sha, approval_raw, receipt, receipt_raw, dir)."""
    entries = []
    if not os.path.lexists(STORE_ROOT / "epochs"):
        return entries
    with store_directory("epochs") as fd:
        names = sorted(os.listdir(fd))
    for name in names:
        if name.startswith(".pending-"):
            raise PublicationError(INCOMPLETE, "incomplete epoch checkpoint publication " + name)
        directory = STORE_ROOT / "epochs" / safe_name(name)
        _private_dir(directory)
        require({p.name for p in directory.iterdir()} == {"checkpoint.json", "approval.json", "receipt.json"},
                "unexpected epoch checkpoint files")
        record_raw = _immutable_bytes(directory / "checkpoint.json")
        approval_raw = _immutable_bytes(directory / "approval.json")
        receipt_raw = _immutable_bytes(directory / "receipt.json")
        receipt = document(receipt_raw)
        require(set(receipt) == {"schema", "action", "checkpointSha256", "approvalSha256", "appliedAt", "marker"}
                and receipt["schema"] == SCHEMA and receipt["action"] == "epoch-checkpoint-applied"
                and receipt["checkpointSha256"] == digest(record_raw)
                and receipt["approvalSha256"] == digest(approval_raw) and type(receipt["appliedAt"]) is int,
                "invalid epoch checkpoint receipt")
        entries.append((document(record_raw), digest(record_raw), approval_raw, receipt, receipt_raw, directory))
    return entries


def epoch_intent(record_sha, receipt_raw, marker, directory):
    return {"format": DURABLE_FORMAT, "checkpointSha256": record_sha, "receiptSha256": digest(receipt_raw),
            "marker": marker, "directory": str(directory)}


def _compute_sealed_index():
    roots = {}
    for record, sha, approval_raw, receipt, receipt_raw, directory in _epoch_entries():
        require(isinstance(record.get("root"), dict), "invalid epoch checkpoint record")
        roots.setdefault(_normal(record["root"]["path"]), []).append(
            (record, sha, approval_raw, receipt, receipt_raw, directory))
    index = {"roots": {}, "files": {}, "bases": set()}
    for root, entries in roots.items():
        entries.sort(key=lambda e: e[0].get("number", 0))
        require([e[0].get("number") for e in entries] == list(range(1, len(entries) + 1))
                and len(entries) <= MAX_EPOCHS, "epoch checkpoints are not contiguous for " + root)
        previous, verified = None, []
        for record, sha, approval_raw, receipt, receipt_raw, directory in entries:
            marker = epoch_marker(root, record["number"], record["root"]["sha256"])
            require(receipt["marker"] == marker, "epoch marker binding changed")
            if incomplete_recovery(marker):
                raise PublicationError(INCOMPLETE, "incomplete epoch checkpoint publication " + marker)
            intent_raw = read_bytes(marker + ".intent")
            require(document(intent_raw) == epoch_intent(sha, receipt_raw, marker, directory),
                    "epoch checkpoint intent changed")
            require_committed_path(Path(marker + ".commit"), intent_raw, "incomplete epoch checkpoint publication")
            require(document(read_bytes(marker)) == {"directory": str(directory), "checkpointSha256": sha,
                                                    "receiptSha256": digest(receipt_raw)},
                    "epoch checkpoint marker changed")
            epoch_approval_check(document(approval_raw), record, sha, receipt["appliedAt"])
            require(record["previous"] == previous, "epoch checkpoint chain broken")
            require(record["root"]["sha256"] == (verified[0]["record"]["root"]["sha256"] if verified
                                                 else record["root"]["sha256"]), "epoch root changed")
            verify_epoch_record(record)
            index["files"].update(record["files"])
            verified.append({"record": record, "sha": sha})
            previous = sha
        index["roots"][root] = verified
        index["bases"].add(verified[-1]["record"]["head"]["directory"])
    return index


def sealed_index():
    return _SEALED_SCOPE if _SEALED_SCOPE is not None else _compute_sealed_index()


def sealed_source(path, raw):
    """True if this stopped predecessor state lies inside a verified sealed epoch."""
    return sealed_index()["files"].get(_normal(path)) == digest(raw)


def epoch_base(root_path):
    """Guard entry: the newest sealed epoch's head state for this root, or None.
    Every epoch marker beside the root must belong to a verified checkpoint."""
    root = Path(_normal(root_path))
    prefix = root.name + ".epoch-"
    markers = [n for n in os.listdir(root.parent) if n.startswith(prefix)]
    epochs = sealed_index()["roots"].get(str(root), [])
    expected = set()
    for entry in epochs:
        name = Path(epoch_marker(root, entry["record"]["number"], entry["record"]["root"]["sha256"])).name
        expected |= {name, name + ".intent", name + ".commit", name + ".commit.observed"}
    require(set(markers) <= expected, "unexpected epoch marker beside the root STOP")
    if not epochs:
        return None
    require(_plain_file_sha(root) == epochs[0]["record"]["root"]["sha256"], "root STOP changed")
    return str(Path(epochs[-1]["record"]["head"]["directory"]) / "state.json")


def epoch_journal_gate(head, reader=None, classify=None):
    """A sealed head must be healthy now, not only `stopped: null`: the complete journal
    interval since the head's cursor, read with the guard's strict reader, must be one
    contiguous stream of this boot with no record the guard would STOP on (the same
    `interval` check a recovery applies). Read-only: the guard state is never written, so a
    refusal latches nothing; the pending records stay for an ordinary guarded STOP/recovery."""
    guard = guard_module()
    try:
        entries, end = interval(head, reader or guard["journal"], classify or guard["problem"])
    except RuntimeError as error:
        raise RuntimeError("journal not healthy since the head's last guard check; sealing refused: "
                           + str(error)) from None
    return len(entries), end


def prepare_epoch(head_path, root_path, backup_path, backup_sha, *, now=None, reader=None, classify=None):
    """Write an epoch checkpoint proposal. Never writes an approval or marker."""
    head_path, root_path = _normal(head_path), _normal(root_path)
    head_raw = read_bytes(head_path)
    head = document(head_raw)
    require(head.get("stopped") is None and isinstance(head.get("recovery"), dict),
            "a healthy recovered head (not stopped) is required for sealing")
    require(head.get("boot") == current_boot(), "boot changed: same-boot sealing only")
    validate_successor(head_path, head)
    reviewed_entries, reviewed_through = epoch_journal_gate(head, reader, classify)
    epochs = sealed_index()["roots"].get(root_path, [])
    number = len(epochs) + 1
    require(number <= MAX_EPOCHS, "epoch limit reached; a further reviewed design is required")
    previous_base = epochs[-1]["record"]["head"]["directory"] if epochs else None
    links, end = _epoch_links(head_path, previous_base)
    head_dir = head["recovery"]["directory"]
    if previous_base:
        require(links[-1] == previous_base and len(links) >= 2, "head does not descend from the sealed base")
    else:
        require(end == root_path, "head does not descend from this root STOP")
    require(_is_sha(backup_sha), "backup checksum required")
    checksum = backup_sha
    backup = path_parts(backup_path)
    with directory_fd(backup.parent) as parent:
        load_package(parent, backup.name, backup_sha, max_files=4096)
    files = {} if previous_base else _root_files(root_path)
    for directory in links:
        files.update(_tree_files(directory, EPOCH_VOLATILE if directory == head_dir else frozenset()))
    record = {"schema": EPOCH_SCHEMA, "action": "epoch-checkpoint", "id": secrets.token_hex(16), "number": number,
              "preparedAt": int(time.time() if now is None else now), "boot": head["boot"],
              "root": {"path": root_path, "sha256": _plain_file_sha(root_path)},
              "previous": epochs[-1]["sha"] if epochs else None,
              "head": {"directory": head_dir, "receiptSha256": head["recovery"]["receiptSha256"],
                       "cursor": head["cursor"]},
              "links": links, "exactDirectories": sorted(links[1:]), "files": files,
              "backupSha256": checksum, "codeHashes": code_hashes(),
              "journalReviewedThrough": reviewed_through, "journalReviewedEntries": reviewed_entries}
    require(read_bytes(head_path) == head_raw, "guard advanced while sealing; stop guarded work first")
    verify_epoch_record(record)
    raw = encode(record)
    with store_directory() as root:
        if "epoch-proposals" not in os.listdir(root):
            os.mkdir("epoch-proposals", 0o700, dir_fd=root)
            os.fsync(root)
    with store_directory("epoch-proposals") as parent:
        write_member(parent, record["id"] + ".json", raw)
        os.fsync(parent)
    return str(STORE_ROOT / "epoch-proposals" / (record["id"] + ".json")), digest(raw)


def apply_epoch(proposal_path, approval_path, *, now=None, reader=None, classify=None):
    """Publish one approved epoch checkpoint (COMMITTED protocol; no automatic retry)."""
    proposal = path_parts(proposal_path)
    require(proposal.parent == STORE_ROOT / "epoch-proposals", "proposal must be in the recovery store")
    record_raw = _immutable_bytes(proposal)
    record, sha = document(record_raw), digest(record_raw)
    approval_raw = read_bytes(approval_path)
    when = int(time.time() if now is None else now)
    epoch_approval_check(document(approval_raw), record, sha, when)
    verify_epoch_record(record)
    root = _normal(record["root"]["path"])
    head_path = str(Path(record["head"]["directory"]) / "state.json")
    with source_lock(head_path):
        head = document(read_bytes(head_path))
        require(head.get("stopped") is None and head.get("recovery", {}).get("receiptSha256")
                == record["head"]["receiptSha256"] and head.get("boot") == record["boot"] == current_boot(),
                "sealed head changed, stopped or left this boot")
        sealed_stream, sealed_boot, sealed_seq = position(record["head"]["cursor"])
        stream, boot, seq = position(head["cursor"])
        require(stream == sealed_stream and boot == sealed_boot and seq >= sealed_seq, "head cursor rolled back")
        validate_successor(head_path, head)
        # Re-check at publication: nothing the guard would STOP on arrived since the head's
        # cursor (it covers the proposal's reviewed interval and every later record).
        epoch_journal_gate(head, reader, classify)
        epochs = _compute_sealed_index()["roots"].get(root, [])
        require(record["number"] == len(epochs) + 1 and record["previous"] == (epochs[-1]["sha"] if epochs else None),
                "epoch checkpoint is not the next epoch of this root")
        marker = epoch_marker(root, record["number"], record["root"]["sha256"])
        require_available(marker)
        target = STORE_ROOT / "epochs" / safe_name(record["id"])
        require(not os.path.lexists(target), "epoch checkpoint already applied")
        receipt_raw = encode({"schema": SCHEMA, "action": "epoch-checkpoint-applied", "checkpointSha256": sha,
                              "approvalSha256": digest(approval_raw), "appliedAt": when, "marker": marker})
        intent_raw = encode(epoch_intent(sha, receipt_raw, marker, target))
        with store_directory() as store:
            if "epochs" not in os.listdir(store):
                os.mkdir("epochs", 0o700, dir_fd=store)
                os.fsync(store)
        publish_file(Path(marker + ".intent"), intent_raw)
        with store_directory("epochs") as parent:
            publish_directory(parent, record["id"], [("checkpoint.json", record_raw, 0o400),
                                                     ("approval.json", approval_raw, 0o400),
                                                     ("receipt.json", receipt_raw, 0o400)])
        publish_file(marker, encode({"directory": str(target), "checkpointSha256": sha,
                                     "receiptSha256": digest(receipt_raw)}))
        commit_path(Path(marker + ".commit"), intent_raw)
    require(epoch_base(root) == head_path, "published epoch does not resolve to the sealed head")
    return marker


def load_source(source_path, depth):
    raw = read_bytes(source_path)
    require(Path(source_path).stat().st_nlink == 1, "hard-linked STOP aliases are not recoverable")
    source = document(raw)
    require(isinstance(source.get("stopped"), str) and source["stopped"], "latched STOP required")
    require(isinstance(source.get("cursor"), str) and source["cursor"], "original journal anchor required")
    require(isinstance(source.get("boot"), str) and source["boot"], "original boot required")
    if "recovery" in source and not sealed_source(source_path, raw):
        # Chaining keeps the full prior audit: the stopped predecessor must
        # itself validate, so no earlier STOP or approval can be discarded.
        # A link inside a sealed epoch is instead verified byte for byte
        # against its operator-approved checkpoint (sealed_index).
        require(depth < MAX_CHAIN, "recovery chain too long")
        validate_successor(source_path, source, depth + 1)
    return raw, source


def prepare_cross_boot(source_path, evidence_path, review_path, successor, snapshot_path, *, history=None,
                       classify=None, boot=None, now=None):
    guard = guard_module()
    history, classify = history or JournalHistory(), classify or guard["problem"]
    boot = (boot or current_boot())
    source_path, evidence_path, review_path, successor, snapshot_path = map(
        absolute, (source_path, evidence_path, review_path, successor, snapshot_path))
    require(not Path(successor).exists(), "successor directory must be new")
    raw, source = load_source(source_path, 0)
    check_chain_room(source)
    require(source["boot"].replace("-", "") != boot.replace("-", ""), "same boot: use prepare")
    sha = digest(raw)
    snapshot_sha, snapshot = snapshot_manifest(snapshot_path)
    evidence_sha = evidence_bundle(evidence_path, sha, source["stopped"], snapshot)
    summaries, gaps = history_review(source, boot, classify, history)
    current = summaries[-1]
    findings = [f for s in summaries for f in s["findings"]]
    review_sha = review_bundle(review_path, sha, findings, snapshot)
    require(read_bytes(source_path) == raw, "original STOP changed during review")
    require_available(registry_path(source_path, sha))
    return {
        "schema": SCHEMA, "mode": CROSS_MODE, "id": secrets.token_hex(16),
        "preparedAt": int(time.time() if now is None else now),
        "sourcePath": source_path, "sourceSha256": sha, "sourceBoot": source["boot"], "boot": boot,
        "registryPath": registry_path(source_path, sha),
        "evidencePath": evidence_path, "evidenceSha256": evidence_sha,
        "reviewPath": review_path, "reviewSha256": review_sha,
        "snapshotPath": snapshot_path, "snapshotSha256": snapshot_sha,
        "successorDirectory": successor, "codeHashes": code_hashes(),
        "history": history_record(summaries, gaps, current["boot"]),
        "unverifiableHistory": bool(gaps),
        "currentBootFirst": current["first"], "currentBootFindings": current["findings"],
        "reviewedThrough": current["last"], "reviewedEntries": current["entries"],
        "reviewedDigest": current["digest"],
    }


def check_cross_plan(plan, boot, depth, *, plan_sha=None, audit_dir=None):
    source_raw, source = load_source(plan["sourcePath"], depth)
    require(digest(source_raw) == plan["sourceSha256"], "original STOP state changed")
    require(plan.get("registryPath") == registry_path(plan["sourcePath"], plan["sourceSha256"]),
            "recovery reservation path changed")
    require(source["boot"] == plan["sourceBoot"] and plan["boot"] == boot
            and plan["sourceBoot"].replace("-", "") != boot.replace("-", ""), "cross-boot plan boot mismatch")
    findings = [f for b in plan["history"]["priorBoots"] for f in b["findings"]] + plan["currentBootFindings"]
    if "format" in plan:
        verify_packaged_evidence(plan, source, findings, audit_dir=audit_dir)
    else:
        snapshot_sha, snapshot = snapshot_manifest(plan["snapshotPath"])
        require(snapshot_sha == plan["snapshotSha256"], "evidence snapshot manifest changed")
        resolution = legacy_evidence(plan, plan_sha, "evidence")
        review = legacy_evidence(plan, plan_sha, "review")
        require(evidence_bundle(None, plan["sourceSha256"], source["stopped"], snapshot, manifest=resolution)
                == plan["evidenceSha256"], "resolution evidence manifest changed")
        require(review_bundle(None, plan["sourceSha256"], findings, snapshot, manifest=review) == plan["reviewSha256"],
                "boot-history review changed")
    return source_raw, source


def apply_cross_boot(plan, plan_raw, approval_raw, *, history, classify, boot, now):
    source_raw, source = check_plan(plan, boot, strict=True, plan_sha=digest(plan_raw))
    check_chain_room(source)
    marker = registry_path(plan["sourcePath"], plan["sourceSha256"])
    require_available(marker)
    count = plan["reviewedEntries"]
    require(type(count) is int and count > 0, "approved journal prefix unavailable")
    summaries, gaps = history_review(source, boot, classify, history, prefix=count)
    current = summaries[-1]
    require(history_record(summaries, gaps, current["boot"]) == plan["history"],
            "prior boot history changed since review")
    require(current["first"] == plan["currentBootFirst"] and current["prefixCursor"] == plan["reviewedThrough"]
            and current["prefixDigest"] == plan["reviewedDigest"], "approved journal prefix changed/missing")
    reviewed = {f["cursor"] for f in plan["currentBootFindings"]}
    new = [f for f in current["findings"] if f["cursor"] not in reviewed]
    require(not new and len(current["findings"]) == len(reviewed),
            "unresolved/new health problem since review; recovery refused")
    require(read_bytes(plan["sourcePath"]) == source_raw, "original STOP changed during recovery")
    return publish(plan, plan_raw, approval_raw, source_raw, marker, current["last"], current["entries"],
                   current["digest"], boot, now, CROSS_MODE)


def publish(plan, plan_raw, approval_raw, source_raw, marker, end, applied, applied_digest, boot, now, mode):
    target = Path(plan["successorDirectory"])
    require(target.is_absolute() and not target.is_symlink(), "invalid successor location")
    if "format" in plan:
        return publish_durable(plan, plan_raw, approval_raw, source_raw, marker, end, applied,
                               applied_digest, boot, now, mode)
    safe_parent(target)
    target.mkdir(mode=0o700)  # exclusive: partial failures cannot be retried into this directory
    write_new(target / "original-stop.json", source_raw)
    write_new(target / "plan.json", plan_raw)
    write_new(target / "approval.json", approval_raw)
    receipt = {
        "schema": SCHEMA, "planSha256": digest(plan_raw), "approvalSha256": digest(approval_raw),
        "originalSha256": plan["sourceSha256"], "appliedAt": now, "initialCursor": end,
        "boot": boot, "successorDirectory": str(target), "registryPath": marker,
        "appliedEntries": applied, "appliedDigest": applied_digest,
    }
    if mode:
        receipt["mode"] = mode
    receipt_raw = encode(receipt)
    write_new(target / "receipt.json", receipt_raw)
    write_new(marker, encode({"receiptSha256": digest(receipt_raw), "directory": str(target)}))
    state = {"boot": boot, "cursor": end, "stopped": None,
             "recovery": {"directory": str(target), "receiptSha256": digest(receipt_raw)}}
    write_new(target / "state.json", encode(state), mode=0o600)
    return str(target / "state.json")


def publish_durable(plan, plan_raw, approval_raw, source_raw, marker, end, applied, applied_digest, boot, now, mode):
    package_id = safe_name(plan["id"])
    target = STORE_ROOT / "sessions" / package_id
    require(str(target) == plan["successorDirectory"], "durable target changed")
    intent = Path(marker + ".intent")
    require_available(marker)
    require(not os.path.lexists(target), "recovery target already exists")
    with store_directory("packages") as parent:
        files, _, index = load_package(parent, package_id, plan["packageSha256"])
    receipt = {"schema": SCHEMA, "planSha256": digest(plan_raw), "approvalSha256": digest(approval_raw),
               "originalSha256": plan["sourceSha256"], "appliedAt": now, "initialCursor": end, "boot": boot,
               "successorDirectory": str(target), "registryPath": marker, "appliedEntries": applied,
               "appliedDigest": applied_digest, "format": DURABLE_FORMAT}
    if mode:
        receipt["mode"] = mode
    receipt_raw = encode(receipt)
    state_raw = encode({"boot": boot, "cursor": end, "stopped": None,
                        "recovery": {"directory": str(target), "receiptSha256": digest(receipt_raw)}})
    intent_raw = encode(recovery_intent(plan, digest(plan_raw), digest(receipt_raw)))
    publish_file(intent, intent_raw)
    checkpoint_intent = new_checkpoint_intent(None, state_raw)
    members = [("original-stop.json", source_raw, 0o400), ("plan.json", plan_raw, 0o400),
               ("approval.json", approval_raw, 0o400), ("receipt.json", receipt_raw, 0o400),
               ("state.json", state_raw, 0o600),
               ("checkpoint.intent", checkpoint_intent, 0o400)]
    with store_directory("sessions") as parent:
        publish_directory(parent, package_id, members,
                          nested=[("evidence", [(key, raw, 0o400) for key, raw in files.items()]
                                   + [("INDEX.json", index, 0o400)])])
    commit_path(target / "checkpoint.commit", checkpoint_intent)
    publish_file(marker, encode({"receiptSha256": digest(receipt_raw), "directory": str(target)}))
    commit_path(Path(marker + ".commit"), intent_raw)
    return str(target / "state.json")


def recovery_intent(plan, plan_sha, receipt_sha):
    return {"format": DURABLE_FORMAT, "planSha256": plan_sha, "receiptSha256": receipt_sha,
            "sourceSha256": plan["sourceSha256"], "successor": plan["successorDirectory"]}


def checkpoint_paths(path):
    prefix = "checkpoint" if path.name == "state.json" else path.name + ".checkpoint"
    return path.with_name(prefix + ".intent"), path.with_name(prefix + ".commit")


def new_checkpoint_intent(previous, raw):
    # A fresh nonce prevents a previously committed token from authorizing
    # a new write even when its resulting state bytes are identical.
    return encode({"before": previous, "stateSha256": digest(raw), "nonce": secrets.token_hex(16)})


def verify_guard_checkpoint(path, state_raw, *, required=False):
    intent, token = checkpoint_paths(Path(path))
    with directory_fd(intent.parent) as parent:
        names = set(os.listdir(parent))
        require(not any(n.startswith(".pending-" + intent.name + "-") for n in names),
                "incomplete guard checkpoint write")
        if not required and intent.name not in names and token.name not in names:
            return
        require(intent.name in names, "incomplete guard checkpoint write")
        intent_raw = read_member(parent, intent.name, immutable=True)
        require_committed(parent, token.name, intent_raw, "incomplete guard checkpoint write")
        record = document(intent_raw)
        require(set(record) == {"before", "stateSha256", "nonce"}
                and (record["before"] is None or _is_sha(record["before"]))
                and isinstance(record["nonce"], str) and re.fullmatch(r"[0-9a-f]{32}", record["nonce"])
                and record["stateSha256"] == digest(state_raw), "guard checkpoint mismatch or state rollback")


def save_guard_state(path, raw):
    """Publish state behind a new, separately bound checkpoint generation."""
    path = Path(path)
    intent_path, token_path = checkpoint_paths(path)
    receipt_path = path.with_name("receipt.json")
    durable = (path.name == "state.json" and os.path.lexists(receipt_path)
               and document(read_bytes(receipt_path)).get("format") == DURABLE_FORMAT)
    try:
        previous = read_bytes(path)
    except FileNotFoundError:
        require(not durable, "durable guard state missing")
        previous = None
    # Also cover the first write on an existing historical successor.
    verify_guard_checkpoint(path, previous or b"", required=durable or previous is None and
                            (os.path.lexists(intent_path) or os.path.lexists(token_path)))
    intent = new_checkpoint_intent(digest(previous) if previous is not None else None, raw)
    publish_file(intent_path, intent, replace=True)
    publish_file(path, raw, replace=True, mode=0o600)
    commit_path(token_path, intent, replace=True)


def validate_successor(state_path, state, depth=0):
    """Called by the normal guard; never grants an exception to new events."""
    global _SEALED_SCOPE
    if depth == 0 and _SEALED_SCOPE is None:
        # One verified view of the sealed epochs for this whole audit walk.
        _SEALED_SCOPE = _compute_sealed_index()
        try:
            return _validate_successor(state_path, state, depth)
        finally:
            _SEALED_SCOPE = None
    return _validate_successor(state_path, state, depth)


def _validate_successor(state_path, state, depth=0):
    state_raw = read_bytes(state_path)
    require(document(state_raw) == state, "successor state changed outside active guard")
    recovery = state.get("recovery")
    require(isinstance(recovery, dict) and set(recovery) == {"directory", "receiptSha256"}, "invalid recovery reference")
    target = Path(recovery["directory"])
    require(target.is_absolute() and Path(state_path).absolute() == target / "state.json", "successor state moved")
    receipt_raw = read_bytes(target / "receipt.json")
    require(digest(receipt_raw) == recovery["receiptSha256"], "recovery receipt changed")
    receipt = document(receipt_raw)
    require(receipt.get("schema") == SCHEMA and receipt.get("successorDirectory") == str(target), "invalid recovery receipt")
    plan_raw, approval_raw = read_bytes(target / "plan.json"), read_bytes(target / "approval.json")
    require(digest(plan_raw) == receipt["planSha256"] and digest(approval_raw) == receipt["approvalSha256"],
            "recovery audit changed")
    plan, approval = document(plan_raw), document(approval_raw)
    approval_check(approval, plan, digest(plan_raw), receipt["appliedAt"])
    require(receipt.get("format") == plan.get("format"), "receipt package format mismatch")
    verify_guard_checkpoint(state_path, state_raw, required="format" in plan)
    if "format" in plan:
        require(not incomplete_recovery(receipt["registryPath"]), "incomplete durable recovery")
        intent_raw = read_bytes(receipt["registryPath"] + ".intent")
        require(document(intent_raw) == recovery_intent(plan, digest(plan_raw), digest(receipt_raw)),
                "recovery intent changed")
        require_committed_path(Path(receipt["registryPath"] + ".commit"), intent_raw, "incomplete durable recovery")
    source_raw, _ = check_plan(plan, state["boot"], depth, plan_sha=digest(plan_raw),
                               audit_dir=target if "format" in plan else None)
    require(receipt.get("mode") == plan.get("mode"), "recovery receipt mode mismatch")
    require(read_bytes(target / "original-stop.json") == source_raw and
            receipt["originalSha256"] == plan["sourceSha256"] and receipt["boot"] == state["boot"],
            "original STOP/audit binding changed")
    expected_marker = registry_path(plan["sourcePath"], plan["sourceSha256"])
    require(receipt["registryPath"] == expected_marker, "invalid recovery registry binding")
    marker = document(read_bytes(expected_marker))
    require(marker == {"receiptSha256": digest(receipt_raw), "directory": str(target)}, "recovery reservation changed")
    start_stream, start_boot, start_sequence = position(receipt["initialCursor"])
    stream, boot, sequence = position(state["cursor"])
    require(stream == start_stream and boot == start_boot and sequence >= start_sequence,
            "successor cursor predates or leaves approved journal stream")


def validate_live_interval(state, entries, end):
    # Ordinary Health.check still classifies every record. This additional
    # check rejects sequence holes after activation as well as before it.
    interval(state, lambda _: (entries, end), lambda _: None)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    inspection = commands.add_parser("inspect", help="read-only eligibility check; never authorizes recovery")
    inspection.add_argument("--source", required=True)
    proposal = commands.add_parser("prepare")
    proposal.add_argument("--source", required=True)
    proposal.add_argument("--evidence", required=True)
    survey = commands.add_parser("history", help="read-only cross-boot history findings; never authorizes recovery")
    survey.add_argument("--source", required=True)
    survey.add_argument("--out", required=True)
    snap = commands.add_parser("snapshot", help="copy evidence files into a new private read-only snapshot")
    snap.add_argument("--out", required=True)
    snap.add_argument("files", nargs="+")
    cross = commands.add_parser("prepare-cross-boot")
    cross.add_argument("--source", required=True)
    cross.add_argument("--evidence", required=True)
    cross.add_argument("--review", required=True)
    cross.add_argument("--snapshot", required=True)
    commands.add_parser("init-store", help="initialize the private persistent Recovery store")
    compatibility = commands.add_parser("prepare-legacy-evidence")
    compatibility.add_argument("--plan", required=True)
    compatibility.add_argument("--role", choices=("evidence", "review"), action="append", required=True)
    compatibility.add_argument("--out", required=True)
    compat_publish = commands.add_parser("install-legacy-evidence")
    compat_publish.add_argument("--plan", required=True)
    compat_publish.add_argument("--record", required=True)
    compat_publish.add_argument("--approval", required=True)
    compat_publish.add_argument("--resolution")
    compat_publish.add_argument("--review")
    journal_archive = commands.add_parser("archive-journal")
    journal_archive.add_argument("--boot", required=True)
    journal_verify = commands.add_parser("verify-journal-archive")
    journal_verify.add_argument("--archive", required=True)
    journal_verify.add_argument("--sha256", required=True)
    backup = commands.add_parser("backup-chain")
    backup.add_argument("--state", required=True)
    backup.add_argument("--out", required=True)
    restore = commands.add_parser("stage-backup")
    restore.add_argument("--backup", required=True)
    restore.add_argument("--sha256", required=True)
    restore.add_argument("--out", required=True)
    inspect_publication = commands.add_parser("publication-status")
    inspect_publication.add_argument("--commit", required=True)
    resolve_publication = commands.add_parser("record-publication-result")
    resolve_publication.add_argument("--commit", required=True)
    resolve_publication.add_argument("--operator-result", required=True)
    resolve_publication.add_argument("--evidence", required=True)
    verify = commands.add_parser("verify-plan", help="read-only validation of a proposed recovery and live journal tail")
    verify.add_argument("--plan", required=True)
    activation = commands.add_parser("apply")
    activation.add_argument("--plan", required=True)
    activation.add_argument("--approval", required=True)
    upgrade_prepare = commands.add_parser("prepare-code-upgrade", help="archive FROM code + diff for an operator-approved upgrade")
    upgrade_prepare.add_argument("--from-dir", required=True)
    upgrade_prepare.add_argument("--out")
    upgrade_prepare.add_argument("--review")
    upgrade_activate = commands.add_parser("activate-code-upgrade", help="run by the NEW code; records the activation receipt")
    upgrade_activate.add_argument("--upgrade", required=True)
    upgrade_activate.add_argument("--approval", required=True)
    epoch_prepare = commands.add_parser("prepare-epoch", help="propose sealing the epoch that ends in a healthy head")
    epoch_prepare.add_argument("--head", required=True)
    epoch_prepare.add_argument("--root", required=True)
    epoch_prepare.add_argument("--backup", required=True)
    epoch_prepare.add_argument("--backup-sha256", required=True)
    epoch_verify = commands.add_parser("verify-epoch", help="read-only: validate every applied epoch of a root")
    epoch_verify.add_argument("--root", required=True)
    epoch_apply = commands.add_parser("apply-epoch", help="publish one operator-approved epoch checkpoint")
    epoch_apply.add_argument("--checkpoint", required=True)
    epoch_apply.add_argument("--approval", required=True)
    args = parser.parse_args()
    try:
        if args.command == "init-store":
            initialize_store()
            print("STORE INITIALIZED", STORE_ROOT)
        elif args.command == "prepare-legacy-evidence":
            print("COMPATIBILITY PROPOSAL ONLY; SHA256=" + prepare_compat(args.plan, args.role, args.out))
        elif args.command == "install-legacy-evidence":
            inputs = {key: value for key, value in (("evidence", args.resolution), ("review", args.review)) if value}
            install_compat(args.plan, args.record, args.approval, inputs)
            print("LEGACY EVIDENCE COPIES VERIFIED AND INSTALLED")
        elif args.command == "archive-journal":
            archive, sha = archive_journal(args.boot)
            print("JOURNAL EVIDENCE ONLY; SHA256=" + sha, archive)
        elif args.command == "verify-journal-archive":
            result = verify_journal_archive(args.archive, args.sha256)
            print("ARCHIVE VERIFIED", result["entries"], "records;", result["sequenceGaps"], "sequence gaps")
        elif args.command == "backup-chain":
            print("BACKUP SEALED; SHA256=" + backup_chain(args.state, args.out))
        elif args.command == "stage-backup":
            stage_backup(args.backup, args.sha256, args.out)
            print("OFFLINE BACKUP STAGED; no live state installed")
        elif args.command == "publication-status":
            result = describe_publication(args.commit)
            print(json.dumps(result, sort_keys=True))
            return 0 if result["status"] == COMMITTED else 2
        elif args.command == "record-publication-result":
            path = record_operator_result(args.commit, args.operator_result, args.evidence)
            print("OPERATOR RESULT RECORDED", path)
        elif args.command == "verify-plan":
            raw = read_bytes(args.plan)
            plan = document(raw)
            boot = current_boot()
            now = int(time.time())
            require(plan["preparedAt"] <= now < plan["preparedAt"] + 3600, "proposal expired")
            _, source = check_plan(plan, boot, strict=True, plan_sha=digest(raw))
            require_available(plan["registryPath"])
            classify = guard_module()["problem"]
            if plan.get("mode") == CROSS_MODE:
                summaries, gaps = history_review(source, boot, classify, JournalHistory(),
                                                 prefix=plan["reviewedEntries"])
                current = summaries[-1]
                require(history_record(summaries, gaps, current["boot"]) == plan["history"]
                        and (current["first"], current["prefixCursor"], current["prefixDigest"])
                        == (plan["currentBootFirst"], plan["reviewedThrough"], plan["reviewedDigest"])
                        and current["findings"] == plan["currentBootFindings"], "journal changed since review")
            else:
                entries, _ = interval(source, guard_module()["journal"], classify)
                prefix = entries[:plan["reviewedEntries"]]
                require(len(prefix) == plan["reviewedEntries"]
                        and (prefix[-1]["__CURSOR"] if prefix else source["cursor"]) == plan["reviewedThrough"]
                        and digest(encode(prefix)) == plan["reviewedDigest"], "journal changed since review")
            print("PLAN VERIFIED; SHA256=" + digest(raw))
        elif args.command == "inspect":
            raw = read_bytes(absolute(args.source)); source = document(raw)
            same_boot = source.get("boot") == current_boot()
            print(json.dumps({"sourceSha256": digest(raw), "latchedStop": bool(source.get("stopped")),
                              "sameBoot": same_boot, "recoveryApplied": False,
                              "eligibility": "same-boot: prepare needs evidence/journal/approval checks" if same_boot else
                              "cross-boot only: history, reviewed findings, prepare-cross-boot and a separate approval required; "
                              "unavailable history is recorded as unverifiable, never as clean"}, sort_keys=True))
            return 0 if same_boot else 2
        elif args.command == "history":
            source_path = absolute(args.source)
            raw, source = load_source(source_path, 0)
            summaries, gaps = history_review(source, current_boot(), guard_module()["problem"], JournalHistory())
            draft = {"note": "FINDINGS DRAFT ONLY; not a review or approval", "sourceStateSha256": digest(raw),
                     "currentBoot": summaries[-1]["boot"], "gaps": gaps,
                     "boots": [{k: v for k, v in s.items() if k not in ("prefixDigest", "prefixCursor")} for s in summaries]}
            write_new(absolute(args.out), encode(draft), mode=0o600)
            print("READ-ONLY HISTORY: %d boots, %d findings, %d gaps; no recovery applied"
                  % (len(summaries), sum(len(s["findings"]) for s in summaries), len(gaps)))
        elif args.command == "snapshot":
            manifest = snapshot_files(args.files, args.out)
            print("SNAPSHOT ONLY; manifest SHA256=" + snapshot_manifest(manifest)[0] + " " + manifest)
        elif args.command == "prepare-cross-boot":
            path, sha = prepare_durable(args.source, args.evidence, args.review, args.snapshot)
            print("CROSS-BOOT PROPOSAL ONLY; plan SHA256=" + sha + " " + str(path))
        elif args.command == "prepare-code-upgrade":
            out = Path(args.out).absolute() if args.out else STORE_ROOT / "upgrades" / secrets.token_hex(16)
            require(out.parent == STORE_ROOT / "upgrades", "new upgrade must use the persistent upgrade store")
            directory, sha = prepare_code_upgrade(args.from_dir, out, args.review)
            print("CODE UPGRADE PREPARED ONLY; upgrade SHA256=" + sha + " " + directory + "; no approval, no activation")
        elif args.command == "activate-code-upgrade":
            upgrade = Path(args.upgrade).absolute()
            require(upgrade.parent == STORE_ROOT / "upgrades", "new activation must use the persistent upgrade store")
            print("CODE UPGRADE ACTIVATED: " + activate_code_upgrade(upgrade, args.approval))
        elif args.command == "prepare":
            path, sha = prepare_durable(args.source, args.evidence)
            print("PROPOSAL ONLY; plan SHA256=" + sha + " " + str(path))
        elif args.command == "apply":
            print("RECOVERY APPLIED: " + apply(args.plan, args.approval, durable_only=True))
        elif args.command == "prepare-epoch":
            path, sha = prepare_epoch(args.head, args.root, args.backup, args.backup_sha256)
            print("EPOCH PROPOSAL ONLY; checkpoint SHA256=" + sha + " " + path)
        elif args.command == "verify-epoch":
            base = epoch_base(args.root)
            epochs = _compute_sealed_index()["roots"].get(_normal(args.root), [])
            print("EPOCHS VERIFIED: %d; base=%s" % (len(epochs), base))
        elif args.command == "apply-epoch":
            print("EPOCH CHECKPOINT APPLIED: " + apply_epoch(args.checkpoint, args.approval))
        return 0
    except (OSError, RuntimeError, ValueError, KeyError, TypeError) as error:
        print("RECOVERY REFUSED: " + str(error))
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
