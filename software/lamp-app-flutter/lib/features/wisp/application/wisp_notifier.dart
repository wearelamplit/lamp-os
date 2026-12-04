import 'dart:async';
import 'dart:math';
import 'dart:typed_data';

import 'package:flutter/foundation.dart' show debugPrint, visibleForTesting;
import 'package:riverpod_annotation/riverpod_annotation.dart';

import '../../control/domain/lamp_color.dart';
import '../../../core/ble/ble_client.dart';
import '../../../core/ble/ble_client_provider.dart';
import '../../../core/ble/uuids.dart';
import '../data/wisp_password_store.dart';
import '../data/wisp_repository.dart';
import 'manual_palette_draft.dart';
import '../domain/tuple_sampler.dart';
import '../domain/wisp_config.dart';
import '../domain/wisp_source_mode.dart';
import '../domain/wisp_status.dart';

part 'wisp_notifier.g.dart';

/// Owns the live [WispStatus] for a single lamp. On build it does one
/// status read (the `wispstatus` page section, or `CHAR_WISP_STATUS` on a
/// lamp without it) and subscribes to the status notify stream; thereafter
/// every wispStatus update from the wisp lands in `state` without a
/// round-trip. The wisp's settings come from the `wispconfig` section when
/// the lamp serves it, re-read whenever the status's `configLastSeenMs`
/// moves, and are merged over whatever the status carried.
///
/// `setOscRole` delegates to the repository and relies on the wisp's
/// on-change broadcast (≤ ~2s) to push the updated status back via
/// CHAR_WISP_STATUS. Optimistically reflects the choice in local state so
/// the picker doesn't lag the tap; the notify either confirms or corrects it.
@Riverpod(name: 'wispNotifierProvider')
class WispNotifier extends _$WispNotifier {
  StreamSubscription<Uint8List>? _sub;
  StreamSubscription<bool>? _connSub;
  late WispRepository _repo;
  final _store = WispPasswordStore();
  // In-memory password cache; seeded from WispPasswordStore on build once
  // the wispMac is known.
  String? _cachedPassword;

  /// Debounce window for the realtime wispOp writes that fire on every
  /// Off-mode color-picker drag tick or manual-palette editor mutation.
  /// 250 ms gives a continuous picker drag ~4 writes/sec: fast enough
  /// to feel realtime, slow enough that NVS wear and BLE bandwidth stay
  /// reasonable.
  static const Duration _offColorDebounce =
      Duration(milliseconds: 250);
  static const Duration _driftDebounce = Duration(milliseconds: 300);
  static const Duration _brightnessDebounce = Duration(milliseconds: 250);

  /// A control op the wisp can silently drop at the BLE write or the mesh
  /// relay. Rather than fire-and-forget, resend up to this many times until
  /// the wisp echoes the change back. The 4×5=20s budget spans the wisp's
  /// ~20s post-change status re-broadcast burst, so a copy clears a coex
  /// blackout; it stays under [_sourceWriteGuard] so the guard can't lapse
  /// mid-retry.
  static const int _writeConfirmAttempts = 4;
  static const Duration _sourceConfirmTimeout = Duration(seconds: 5);

  /// Sum of every resend's confirm window. An unconfirmed op surfaces failure
  /// after this long when each BLE write returns promptly.
  @visibleForTesting
  static Duration get writeConfirmBudget =>
      _sourceConfirmTimeout * _writeConfirmAttempts;

  /// One attempt's confirm window.
  @visibleForTesting
  static Duration get writeConfirmWindow => _sourceConfirmTimeout;

  Timer? _offColorWriteTimer;
  Timer? _driftWriteTimer;
  Timer? _brightnessWriteTimer;
  (int, int)? _pendingDrift; // (intervalMs, fadePct)
  int? _pendingBrightness;

  /// Optimistic-write guard for [setSource]. The wisp's response chain
  /// is: app BLE-writes wispOp → relay lamp forwards via MSG_CONTROL_OP
  /// → wisp dispatches setSource → triggerOnChange emits new wispStatus
  /// → wispStatus relays back to lamps → BLE notify fires. During that
  /// round-trip (up to seconds, especially via multi-hop relay), the
  /// relay lamp keeps notifying its CACHED wispStatus, still carrying
  /// the previous `source`. Adopting one would flip the picker back and,
  /// worse, replace the palette with the stale mode's contents (OFF →
  /// stale Manual with an empty palette). While the guard is armed, a
  /// status whose `source` doesn't match the pending mode is stale: it's
  /// dropped whole, not adopted. The guard releases when the wisp
  /// confirms (a status whose source == pending), and only falls back to
  /// the timeout if no confirmation arrives. The timeout sits well past a
  /// multi-hop round-trip so it can't strand the picker in optimistic
  /// state, then lets ground truth through so the user can retry.
  static const Duration _sourceWriteGuard = Duration(seconds: 22);
  WispSourceMode? _pendingSourceMode;
  DateTime? _pendingSourceUntil;

  // Bumped on every setSource. A superseded call reads its captured epoch back
  // as stale and stops resending, so an older mode's late resend can't land
  // after a newer one.
  int _setSourceEpoch = 0;

  // Bumped on every setManualPalette, the same way [_setSourceEpoch] is.
  int _paletteSaveEpoch = 0;

  /// The first op `seq` this notifier sends (a palette save or a palette
  /// style pick), 1..65535. Random, so two phones rarely start on the same one.
  @visibleForTesting
  static int Function() debugSeqStart = () => Random().nextInt(_seqMax) + 1;
  static const int _seqMax = 65535;
  int? _lastSeq;

  // Palette comes from the dedicated `wisppalette` page section, not the
  // status char (whose palette-less NOTIFY would clobber it). A status
  // stating a palette other than the one held triggers a fresh section read.
  // The editor draft and the saved palette live in
  // manualPaletteDraftProvider, which outlives this notifier.
  bool _manualPaletteWriteFailed = false;

  List<LampColor> get _draft =>
      ref.read(manualPaletteDraftProvider(lampId)).colors;
  List<LampColor> get _savedManualPalette =>
      ref.read(manualPaletteDraftProvider(lampId)).saved;
  void _setDraft(List<LampColor> colors) =>
      ref.read(manualPaletteDraftProvider(lampId).notifier).set(colors);
  void _setSaved(List<LampColor> colors) =>
      ref.read(manualPaletteDraftProvider(lampId).notifier).setSaved(colors);

  bool _paletteKnown = false;
  // Moves each time a known palette turns unknown; see [setManualPalette].
  int _paletteLosses = 0;
  bool get _currentPaletteKnown => _paletteKnown;
  set _currentPaletteKnown(bool known) {
    if (_paletteKnown && !known) _paletteLosses++;
    _paletteKnown = known;
  }

  bool _paletteRereadInFlight = false;

  // The Manual palette id (`manualId`) each wisp stated last: null after a
  // reconnect until it states one again.
  final Map<String, String?> _manualIds = {};
  // The `manualSeq` each such wisp echoed last.
  final Map<String, int> _manualSeqs = {};
  // The `swatchesSeq` each wisp's latest own status echoed, 0 for none.
  final Map<String, int> _swatchesSeqs = {};
  // The wisp the known palette belongs to, the wisp of the latest present
  // status, and whether the wisp sent that status (the lamp's hello-only
  // merge did not).
  String? _paletteMac;
  String? _statusMac;
  bool _statusFromWisp = false;

  Set<String>? _claimedMacs;
  Map<String, ({LampColor base, LampColor shade})> _livePaint = const {};
  bool _claimsReadInFlight = false;
  DateTime? _lastClaimsReadAt;
  DateTime? _lastStatusPollAt;

  /// True from a shuffle tap until a claims read, started after the wisp
  /// reported a new shuffle seed, shows [_livePaint] changed from the tap, so
  /// the preview can flag the residual mesh-relay lag instead of
  /// silently showing pre-shuffle colors. Bounded by [_recalcFallback] so a
  /// shuffle that produces no visible change (e.g. no claimed lamps) can't
  /// hang the indicator.
  static const Duration _recalcFallback = Duration(seconds: 8);
  bool _colorsRecalculating = false;
  Map<String, ({LampColor base, LampColor shade})>? _shuffleSnapshot;
  Timer? _recalcFallbackTimer;

  // The wisp's shuffle seed when Shuffle was tapped, null when unknown, and
  // whether a status or config has since reported a different one. Until the
  // seed moves the wisp may not have re-rolled, and a drift step alone can
  // change the chips, so no claims read ends [colorsRecalculating] before.
  int? _shuffleSeedAtTap;
  bool _shuffleSeedMoved = false;

  /// True while a shuffle's new colors haven't propagated back through
  /// CHAR_WISP_CLAIMS yet. Drives a "recalculating" hint on the preview.
  bool get colorsRecalculating => _colorsRecalculating;

  /// The set of lamp mesh macs the wisp currently claims, or null while
  /// the first CHAR_WISP_CLAIMS read is in flight. Empty set means the
  /// wisp reported count=0 (no claims / stale).
  Set<String>? get claimedMacs => _claimedMacs;

  /// Live paint colors keyed by uppercase colon-hex MAC, as broadcast by the
  /// wisp and relayed via CHAR_WISP_CLAIMS. A MAC absent from this map has
  /// no live color yet; callers fall back to predictTuple.
  Map<String, ({LampColor base, LampColor shade})> get livePaint => _livePaint;

  /// The last manual palette known saved on the wisp for this lamp, from a
  /// palette read or a confirmed save. Empty until either.
  List<LampColor> get savedManualPalette => _savedManualPalette;

  /// True when the last manual-palette write exhausted its retries without
  /// the wisp echoing it back. Drives the editor's "not saved" indicator;
  /// cleared once a later write confirms.
  bool get manualPaletteWriteFailed => _manualPaletteWriteFailed;

  /// The in-flight editor draft. Mutates as the user adds, edits, reorders
  /// or deletes swatches; flushed to the wisp by [setManualPalette]. Widgets
  /// should watch [manualPaletteDraftProvider] directly to rebuild on edit.
  List<LampColor> get draftManualPalette => _draft;

  /// True when the editor has unsaved changes. Drives the save button's
  /// enabled state in the UI.
  bool get manualPaletteDirty {
    final draft = _draft;
    if (draft.length != _savedManualPalette.length) return true;
    for (var i = 0; i < draft.length; i++) {
      if (draft[i] != _savedManualPalette[i]) return true;
    }
    return false;
  }

  /// True while the wisp is present but its palette hasn't been received
  /// from the read leg yet. Drives a loading placeholder in the editor.
  bool get paletteLoading =>
      (state.value?.present ?? false) && !_currentPaletteKnown;

  // Latest wispConfig from the `wispconfig` section and the wisp it belongs
  // to; merged over the config fields of every status from that wisp.
  WispConfig? _config;
  String? _configMac;
  int? _lastConfigSeenMs;
  bool _configRereadInFlight = false;
  bool _statusRereadInFlight = false;
  DateTime? _lastConfigPollAt;

  // A config read skipped while another read held the link; it runs as soon
  // as the link is free.
  bool _configReadOwed = false;

  // While a split status's wisp has no config held, re-poll and re-read on a
  // backoff. No notify follows when the lamp already held that config, and the
  // next one may be the 30 s heartbeat.
  Timer? _configRefillTimer;

  // Settings writes sent, and how many of them a config read has covered
  // since. The wisp re-sends no config for a write it never applied, so the
  // refill reads it back until the two match.
  int _settingsWrites = 0;
  int _settingsWritesReadBack = 0;
  Duration _configRefillDelay = _configRefillFirst;
  static const Duration _configRefillFirst = Duration(seconds: 1);
  static const Duration _configRefillMax = Duration(seconds: 30);

  /// How long after a settings write the app reads the wisp's config back.
  @visibleForTesting
  static Duration debugConfigReadBackDelay = const Duration(seconds: 5);

  // Every status the wisp sent, config merged, ahead of the source-write
  // guard. The confirm waits listen here so a status that only a section
  // re-read could recover still confirms. Only wisp statuses land here. The
  // held state can be optimistic, and a confirm read off it confirms itself.
  late StreamController<WispStatus> _incoming;

  // Every opSeq the wisp reports, from a status or a `wispconfig` read.
  late StreamController<int> _opSeqs;

  // Every `wispconfig` read, with the wisp it was read for and the lamp's
  // `configLastSeenMs` stamp it was read under.
  late StreamController<({String? mac, int? stamp, WispConfig config})>
      _configReads;

  final _stylePick = _ConfigPick<PaletteStyle>();
  final _oscPick = _ConfigPick<_OscPick>();

  /// One attempt's confirm window for a setting that confirms on a config
  /// read: the op's status, the config 250 ms to 2 s after it, then the
  /// notify and the section read.
  @visibleForTesting
  static Duration debugConfigConfirmWindow = const Duration(seconds: 10);

  // FbpBleClient has no internal lock, so two concurrent characteristic
  // reads stall the GATT flow on Android; every read here skips while
  // another is in flight. A skipped config read runs once the link is free;
  // the others retry on the next notify.
  bool get _readBusy =>
      _paletteRereadInFlight ||
      _claimsReadInFlight ||
      _configRereadInFlight ||
      _statusRereadInFlight;

  bool _disposed = false;

  @override
  Future<WispStatus> build(String lampId) async {
    final ble = ref.read(bleClientProvider);
    _cachedPassword = null;
    _repo = WispRepository(ble, lampId);

    _currentPaletteKnown = false;
    _paletteRereadInFlight = false;
    _manualIds.clear();
    _manualSeqs.clear();
    _swatchesSeqs.clear();
    _paletteMac = null;
    _statusMac = null;
    _statusFromWisp = false;

    _claimedMacs = null;
    _livePaint = const {};
    _claimsReadInFlight = false;
    _lastClaimsReadAt = null;
    _lastStatusPollAt = null;
    _colorsRecalculating = false;
    _shuffleSnapshot = null;
    _shuffleSeedAtTap = null;
    _shuffleSeedMoved = false;

    _config = null;
    _configMac = null;
    _lastConfigSeenMs = null;
    _configRereadInFlight = false;
    _statusRereadInFlight = false;
    _lastConfigPollAt = null;
    _configReadOwed = false;
    _configRefillTimer = null;
    _configRefillDelay = _configRefillFirst;
    _settingsWrites = 0;
    _settingsWritesReadBack = 0;
    final incoming = _incoming = StreamController<WispStatus>.broadcast();
    final opSeqs = _opSeqs = StreamController<int>.broadcast();
    final configReads = _configReads = StreamController<
        ({String? mac, int? stamp, WispConfig config})>.broadcast();
    _stylePick.clear();
    _oscPick.clear();

    ref.onDispose(() {
      _disposed = true;
      _sub?.cancel();
      _connSub?.cancel();
      unawaited(incoming.close());
      unawaited(opSeqs.close());
      unawaited(configReads.close());
      _offColorWriteTimer?.cancel();
      _driftWriteTimer?.cancel();
      _brightnessWriteTimer?.cancel();
      _recalcFallbackTimer?.cancel();
      _configRefillTimer?.cancel();
    });

    debugPrint('[wisp_notifier] build lamp=$lampId -- waiting for connect');

    // Wait until connected before subscribing or reading.
    // `watchConnected` emits the current state on listen; this awaits the
    // first `true` to avoid racing the GATT layer with a BleNotFound.
    await ble.watchConnected(lampId).firstWhere((connected) => connected);

    // If the notifier was disposed during the await (user navigated to a
    // different lamp before connect resolved), bail. Mutating `state` or
    // touching `ref` after dispose throws.
    if (_disposed) {
      debugPrint(
        '[wisp_notifier] build lamp=$lampId -- disposed during connect await, bailing',
      );
      return WispStatus.empty;
    }

    debugPrint(
      '[wisp_notifier] build lamp=$lampId -- connected, subscribing + reading',
    );

    // An untouched draft only repeats what an earlier visit read, and the
    // wisp may have changed or emptied its palette since. Start this visit
    // from nothing, as a first visit does, so its own read seeds the editor.
    if (_draftUntouched) {
      ref.read(manualPaletteDraftProvider(lampId).notifier).clear();
    }

    // The lamp is unbonded, so its notify subscription dies with the link
    // and has to be renewed on every reconnect.
    var linkUp = true;
    _connSub = ble.watchConnected(lampId).listen((connected) {
      if (!connected) {
        linkUp = false;
        return;
      }
      if (linkUp) return;
      linkUp = true;
      _subscribeStatus(ble);
      _restartConfigRefill();
      _forgetPaletteOnReconnect();
    });

    // Subscribe before the initial read to never miss a notify that
    // fires between the read returning and the listener attaching.
    _subscribeStatus(ble);

    try {
      // The lamp gates the CHAR_WISP_STATUS read on the AES-GCM auth
      // handshake, which completes a beat after the `connected` edge; a
      // pre-auth read comes back empty (present == false). Retry briefly to
      // cover that window. Kept tight (2x1.5s) so a genuinely wisp-less lamp
      // resolves fast rather than sitting in loading; the notify subscription
      // (already attached above) catches anything slower.
      var initial = await _readStatusNoted() ?? WispStatus.empty;
      if (_disposed) return WispStatus.empty;
      for (var attempt = 0; !initial.present && attempt < 2; attempt++) {
        await Future.delayed(const Duration(milliseconds: 1500));
        if (_disposed) return WispStatus.empty;
        // A notify may have landed a present status during the wait; prefer it
        // so the retry's stale empty read can't clobber it.
        final live = state.value;
        if (live != null && live.present) {
          initial = live;
          break;
        }
        initial = await _readStatusNoted() ?? WispStatus.empty;
        if (_disposed) return WispStatus.empty;
      }
      // Palette rides its own reliable section read, decoupled from the
      // notify-clobbered status char. Awaited before _loadClaims so the two
      // BLE reads don't collide on FbpBleClient's lockless flow.
      await _readManualPaletteSection(initial, bumpState: false);
      if (_disposed) return WispStatus.empty;
      if (initial.present && _repo.wispSectionsSupported) {
        await _readConfigSection(initial, emit: false);
        if (_disposed) return WispStatus.empty;
        initial = _withHeldConfig(initial);
      }
      // Seed the in-memory password cache from persistent storage.
      final mac = initial.wispMac;
      if (mac != null) {
        try {
          _cachedPassword = await _store.load(mac);
          _repo.updatePassword(_cachedPassword);
        } catch (_) {
          // SharedPreferences unavailable (test env without mock setup);
          // password stays null, ops go plaintext.
        }
      }
      unawaited(_loadClaims());
      _scheduleConfigRefill(initial);
      debugPrint(
        '[wisp_notifier] initial-read lamp=$lampId '
        'wispMac=${initial.wispMac} present=${initial.present} '
        'source=${initial.source}',
      );
      return initial;
    } catch (e) {
      // GATT can still fail after connected==true if the link drops.
      // Return empty so the UI doesn't hang; the notify subscription catches
      // it up when the next status broadcast lands.
      debugPrint(
        '[wisp_notifier] initial-read FAILED lamp=$lampId -- '
        'returning empty. err=$e',
      );
      return WispStatus.empty;
    }
  }

  void _subscribeStatus(BleClient ble) {
    _sub?.cancel();
    _sub = ble
        .subscribe(lampId, BleUuids.controlService, BleUuids.wispStatus)
        .listen((bytes) {
      if (_disposed) return;
      final next = WispStatus.fromBytes(bytes);
      if (next.configLastSeenMs != null) _repo.noteWispSections();
      // An empty or MTU-truncated notify on a lamp that serves the status
      // whole: re-read it there rather than drop the update.
      if (!next.present && _repo.wispSectionsSupported) {
        unawaited(_rereadStatusSection());
        return;
      }
      _onIncoming(next);
    }, onError: (Object e, StackTrace st) {
      debugPrint('[wisp_notifier] notify-stream error lamp=$lampId: $e');
    }, onDone: () {
      debugPrint('[wisp_notifier] notify-stream done lamp=$lampId');
    });
  }

  /// Read the wisp's manual palette from its dedicated section, decide
  /// whether the palette is known, and seed the editor. The rules are in
  /// docs/dev/networking.md (`manualId`).
  /// [WispRepository.readManualPalette] never throws. Serialized against
  /// [_loadClaims] via the in-flight flags, since FbpBleClient has no
  /// internal lock and two concurrent reads stall the flow.
  /// [bumpState] re-emits after ingesting so a notify-triggered re-read paints
  /// the new palette. Off during build: emitting there resolves the provider's
  /// future early, letting an optimistic write land before build's return
  /// clobbers it.
  Future<void> _readManualPaletteSection(
    WispStatus forStatus, {
    bool bumpState = true,
  }) async {
    if (_readBusy || _disposed) return;
    _paletteRereadInFlight = true;
    try {
      final read = await _repo.readManualPalette();
      if (_disposed) return;
      final mac = forStatus.wispMac;
      // A read for a status the wisp did not send may have been served from
      // an empty or stale lamp cache, whatever status lands meanwhile.
      final counts = forStatus.fromWisp && _heardInFull(mac);
      final known = read != null &&
          counts &&
          WispRepository.statusManualId(read) == _manualIds[mac];
      _currentPaletteKnown = known;
      if (known) {
        _paletteMac = mac;
        _ingestManualPalette(read);
      }
      if (bumpState) _bumpState();
    } finally {
      _paletteRereadInFlight = false;
      _onReadDone();
    }
  }

  /// Seed the editor from a freshly-read palette, the draft's only seed. A
  /// draft that differs from the previous saved palette, an emptied one
  /// included, is the user's edit and stays.
  void _ingestManualPalette(List<LampColor> palette) {
    if (_palettesEqual(_savedManualPalette, palette)) return;
    final wasDraftPristine = _draftUntouched;
    _setSaved(palette);
    if (wasDraftPristine) {
      _setDraft(palette);
    }
  }

  bool get _draftUntouched => _palettesEqual(_draft, _savedManualPalette);

  static bool _palettesEqual(List<LampColor> a, List<LampColor> b) {
    if (a.length != b.length) return false;
    for (var i = 0; i < a.length; i++) {
      if (a[i] != b[i]) return false;
    }
    return true;
  }

  // Serialized against the palette re-read: FbpBleClient has no internal lock,
  // so two concurrent characteristic reads stall the GATT flow on Android.
  Future<void> _loadClaims() async {
    if (_readBusy || _disposed) return;
    _claimsReadInFlight = true;
    final seedMoved = _shuffleSeedMoved;
    try {
      final parsed = await _repo.readClaims();
      if (_disposed) return;
      _claimedMacs = parsed?.macs;
      _livePaint = parsed?.colors ?? const {};
      final snapshot = _shuffleSnapshot;
      if (_colorsRecalculating &&
          seedMoved &&
          snapshot != null &&
          !_livePaintEqual(_livePaint, snapshot)) {
        _colorsRecalculating = false;
        _shuffleSnapshot = null;
        _recalcFallbackTimer?.cancel();
        _recalcFallbackTimer = null;
      }
      _bumpState();
    } finally {
      _claimsReadInFlight = false;
      _onReadDone();
    }
  }

  static bool _livePaintEqual(
    Map<String, ({LampColor base, LampColor shade})> a,
    Map<String, ({LampColor base, LampColor shade})> b,
  ) {
    if (a.length != b.length) return false;
    for (final e in a.entries) {
      if (b[e.key] != e.value) return false;
    }
    return true;
  }

  /// Adopt a status from a notify or a section re-read: merge the held
  /// config, publish it to the confirm waits, then apply the source-write
  /// guard and the palette / config / claims re-read triggers.
  void _onIncoming(WispStatus raw) {
    if (_disposed) return;
    if (_stylePick.overriddenBy(raw.wispMac, raw.swatchesSeq)) {
      unawaited(_reassertStyle());
    }
    var next = _withHeldConfig(raw);
    final paletteWasKnown = _currentPaletteKnown;
    _notePaletteStatus(next);
    _incoming.add(next);
    _opSeqs.add(next.opSeq);
    // A frame that decodes to "no wisp" while already holding a present
    // status is a transient empty/short BLE notify. Drop it to prevent
    // the icon, source, and palette from blinking out for a tick.
    if (!next.present && (state.value?.present ?? false)) {
      return;
    }
    final guarded = _applySourceWriteGuard(next);
    if (guarded == null) {
      debugPrint(
        '[wisp_notifier] notify lamp=$lampId dropped stale source echo '
        'source=${next.source} pending=$_pendingSourceMode',
      );
      if (paletteWasKnown && !_currentPaletteKnown) _bumpState();
      return;
    }
    next = guarded;
    _noteShuffleSeed(next);
    _maybeRereadForPalette(next);
    _maybeRereadConfig(next);
    // Throttle: claims change rarely; re-read at most once per ~3 s so this
    // doesn't issue a BLE read on every ~2 s wispStatus notify.
    final notifyNow = DateTime.now();
    final lastRead = _lastClaimsReadAt;
    if (_colorsRecalculating ||
        lastRead == null ||
        notifyNow.difference(lastRead) >= const Duration(seconds: 3)) {
      _lastClaimsReadAt = notifyNow;
      unawaited(_loadClaims());
    }
    state = AsyncData(next);
    _scheduleConfigRefill(next);
    debugPrint(
      '[wisp_notifier] notify lamp=$lampId '
      'wispMac=${next.wispMac} present=${next.present} source=${next.source}',
    );
  }

  // A build read, noted before the source-write guard as `_onIncoming` notes
  // a notify, so a status the guard holds off still names its wisp.
  Future<WispStatus?> _readStatusNoted() async {
    final raw = await _repo.readStatus();
    _notePaletteStatus(raw);
    return _applySourceWriteGuard(raw);
  }

  Future<void> _rereadStatusSection() async {
    if (_readBusy || _disposed) return;
    _statusRereadInFlight = true;
    final WispStatus status;
    try {
      status = await _repo.readStatus();
    } catch (e) {
      debugPrint('[wisp_notifier] status re-read failed lamp=$lampId: $e');
      return;
    } finally {
      _statusRereadInFlight = false;
      _onReadDone();
    }
    if (_disposed || !status.present) return;
    _onIncoming(status);
  }

  /// [status] with the held config merged in, when the config came from the
  /// same wisp, and the settings still confirming laid over it.
  WispStatus _withHeldConfig(WispStatus status) {
    final config = _config;
    var out = status;
    if (config != null &&
        status.wispMac != null &&
        status.wispMac == _configMac) {
      out = status.withConfig(config, seenMs: _lastConfigSeenMs);
    }
    final style = _stylePick.heldFor(out.wispMac, out.swatchesSeq);
    if (style != null) out = out.copyWith(paletteStyle: style);
    final osc = _oscPick.heldFor(out.wispMac);
    if (osc != null) {
      out = out.copyWith(
        oscMode: osc.mode,
        oscSlot: osc.slot,
        oscAddr: osc.address,
      );
    }
    return out;
  }

  // Bounded wait for an in-flight read, so a caller that needs the section's
  // current contents reads it rather than skipping as busy.
  Future<void> _awaitReadsIdle() async {
    final deadline = DateTime.now().add(_readIdleTimeout);
    while (_readBusy && !_disposed && DateTime.now().isBefore(deadline)) {
      await Future<void>.delayed(const Duration(milliseconds: 20));
    }
  }

  static const Duration _readIdleTimeout = Duration(seconds: 3);

  // The lamp stamps configLastSeenMs when a wispConfig lands; a new stamp
  // means the section holds something to read. A busy read leaves the stamp
  // unconsumed and is owed once reads go idle.
  void _maybeRereadConfig(WispStatus next) {
    final seen = next.configLastSeenMs;
    if (seen == null || seen == _lastConfigSeenMs) return;
    unawaited(_readConfigSection(next));
  }

  /// Read the `wispconfig` section for the wisp [forStatus] describes and
  /// hold it. With [emit], re-publish the current status with it merged.
  /// Returns the config read, or null when the read was skipped as busy (and
  /// is then owed), failed, or found none.
  Future<WispConfig?> _readConfigSection(
    WispStatus forStatus, {
    bool emit = true,
  }) async {
    if (_disposed) return null;
    if (_readBusy) {
      _configReadOwed = true;
      return null;
    }
    _configRereadInFlight = true;
    final WispConfig? config;
    try {
      config = await _repo.readConfig();
    } finally {
      _configRereadInFlight = false;
      _onReadDone();
    }
    if (_disposed || config == null) return null;
    _config = config;
    _configMac = forStatus.wispMac;
    _lastConfigSeenMs = forStatus.configLastSeenMs;
    _configReads.add((
      mac: forStatus.wispMac,
      stamp: forStatus.configLastSeenMs,
      config: config,
    ));
    if (!emit) return config;
    final cur = state.value;
    if (cur == null) return config;
    final merged = _withHeldConfig(cur);
    _noteShuffleSeed(merged);
    _opSeqs.add(merged.opSeq);
    state = AsyncData(merged);
    return config;
  }

  void _onReadDone() {
    if (!_configReadOwed || _readBusy || _disposed) return;
    final cur = state.value;
    if (cur == null) return;
    _configReadOwed = false;
    unawaited(_readConfigSection(cur));
  }

  bool _configToRead(WispStatus? status) =>
      status != null &&
      status.present &&
      status.configSplit &&
      (!status.configKnown || _settingsWrites != _settingsWritesReadBack);

  void _restartConfigRefill() {
    _configRefillTimer?.cancel();
    _configRefillTimer = null;
    _configRefillDelay = _configRefillFirst;
    final cur = state.value;
    if (cur != null) _scheduleConfigRefill(cur);
  }

  void _scheduleConfigRefill(WispStatus status) {
    if (_disposed) return;
    if (!_configToRead(status)) {
      _configRefillTimer?.cancel();
      _configRefillTimer = null;
      _configRefillDelay = _configRefillFirst;
      return;
    }
    if (_configRefillTimer != null) return;
    _configRefillTimer = Timer(_configRefillDelay, () async {
      _configRefillTimer = null;
      final cur = state.value;
      if (_disposed || !_configToRead(cur)) return;
      final writes = _settingsWrites;
      final next = _configRefillDelay * 2;
      _configRefillDelay = next > _configRefillMax ? _configRefillMax : next;
      // Every build read can land before the auth handshake, and a lamp with
      // no config cached merges no configLastSeenMs, so nothing else marks
      // the sections. A lamp before 1.2.8 never serves them.
      if (!_repo.wispSectionsSupported) await _rereadStatusSection();
      if (_disposed) return;
      if (_repo.wispSectionsSupported) {
        await pollConfig();
        if (_disposed) return;
        final read = await _readConfigSection(state.value ?? cur!);
        if (read != null) _settingsWritesReadBack = writes;
      }
      final after = state.value;
      if (after != null) _scheduleConfigRefill(after);
    });
  }

  // Read the config back once a settings write has had time to land, so a
  // write the wisp never applied stops showing.
  void _readBackAfterWrite() {
    if (_disposed) return;
    _settingsWrites++;
    _configRefillTimer?.cancel();
    _configRefillTimer = null;
    _configRefillDelay = debugConfigReadBackDelay;
    final cur = state.value;
    if (cur != null) _scheduleConfigRefill(cur);
  }

  void _noteShuffleSeed(WispStatus status) {
    final atTap = _shuffleSeedAtTap;
    if (atTap != null && status.configKnown && status.shuffleSeed != atTap) {
      _shuffleSeedMoved = true;
    }
  }

  // Whether the latest present status is one [mac] sent. Until then the
  // lamp's palette cache may be empty or another wisp's.
  bool _heardInFull(String? mac) =>
      mac != null && mac == _statusMac && _statusFromWisp;

  // A present status, before the source-write guard and the read-busy skip:
  // note the palette its wisp states, and return the palette to unknown when
  // it states none or one other than the one held from that wisp, when the
  // lamp now relays another wisp, or when the wisp did not send it.
  void _notePaletteStatus(WispStatus status) {
    final mac = status.wispMac;
    if (mac == null) return;
    if (status.fromWisp) _swatchesSeqs[mac] = status.swatchesSeq;
    if (!status.fromWisp) _currentPaletteKnown = false;
    final stated = status.manualId;
    if (stated == null) {
      _currentPaletteKnown = false;
    } else {
      _manualIds[mac] = stated;
      _manualSeqs[mac] = status.manualSeq;
      if (mac != _paletteMac ||
          stated != WispRepository.statusManualId(_savedManualPalette)) {
        _currentPaletteKnown = false;
      }
    }
    if (_paletteMac != null && _paletteMac != mac) {
      _currentPaletteKnown = false;
    }
    _statusMac = mac;
    _statusFromWisp = status.fromWisp;
  }

  // Another phone may have changed the palette while the link was down, so it
  // is unknown until the wisp states it again.
  void _forgetPaletteOnReconnect() {
    _manualIds.updateAll((_, _) => null);
    _currentPaletteKnown = false;
    _bumpState();
  }

  // Start the palette read a status calls for, by the rules in
  // docs/dev/networking.md (`manualId`). A read skipped while another is busy
  // waits for the next status.
  void _maybeRereadForPalette(WispStatus next) {
    if (!next.fromWisp || next.manualId == null || _readBusy) return;
    if (!_currentPaletteKnown) unawaited(_readManualPaletteSection(next));
  }

  /// Select the Straylight palette role. Optimistically updates local
  /// state; the next status notify replaces it with the wisp's view.
  ///
  /// On BLE write failure, rolls the optimistic state back to its pre-call
  /// snapshot before rethrowing, so the picker never sticks on a role the
  /// wisp never received.
  Future<void> setOscRole(OscRole role) async {
    final prev = state;
    final cur = state.value ?? WispStatus.empty;
    state = AsyncData(cur.copyWith(oscRole: role));
    try {
      await _repo.setOscRole(role);
    } catch (e, st) {
      debugPrint('WispNotifier.setOscRole($role) failed: $e\n$st');
      if (_disposed) rethrow;
      state = _withPending(prev);
      rethrow;
    }
  }

  /// Push WiFi credentials to the wisp. The wisp persists into NVS and
  /// kicks `WifiLink::reconnect()`; connection state surfaces back through
  /// `WispStatus.wifiConnected` on the next status notify.
  ///
  /// No optimistic flip of `wifiConnected`: the wisp may fail to associate
  /// (wrong password, AP out of range), so the badge reflects only what
  /// the wisp reports. The UI tracks "save sent" via its own local flag.
  Future<void> setWifi(String ssid, String password) async {
    try {
      await _repo.setWifi(ssid, password);
    } catch (e, st) {
      debugPrint('WispNotifier.setWifi() failed: $e\n$st');
      rethrow;
    }
  }

  /// Ask the wisp to re-attempt WiFi with its stored credentials, clearing a
  /// channel-mismatch rejection. The wisp's connection state surfaces back
  /// through `WispStatus` on the next status notify; no optimistic flip here.
  Future<void> wifiReconnect() async {
    try {
      await _repo.wifiReconnect();
    } catch (e, st) {
      debugPrint('WispNotifier.wifiReconnect() failed: $e\n$st');
      rethrow;
    }
  }

  /// Pick the color the wisp renders on its own 30-pixel ring while
  /// sourceMode is Off. Off mode keeps PaintDistributor held off;
  /// this color exists only on the wisp ring. Optimistically reflects
  /// in local state; BLE write is debounced at [_offColorDebounce]
  /// (~4 writes/sec) to bound NVS wear.
  ///
  /// No rollback on failure; the wisp's next status notify corrects
  /// local state if the write missed.
  Future<void> setOffColor(LampColor color) async {
    final cur = state.value ?? WispStatus.empty;
    state = AsyncData(cur.copyWith(offColor: color));
    _offColorWriteTimer?.cancel();
    _offColorWriteTimer = Timer(_offColorDebounce, () async {
      try {
        await _repo.setOffColor(color);
      } catch (e, st) {
        debugPrint('WispNotifier.setOffColor write failed: $e\n$st');
      }
    });
  }

  /// Set the wisp's human-readable name. No optimistic state: the wisp
  /// echoes the new name back through wispStatus on the next notify.
  Future<void> setName(String name) async {
    try {
      await _repo.setName(name);
    } catch (e, st) {
      debugPrint('WispNotifier.setName() failed: $e\n$st');
      rethrow;
    }
  }

  /// Set or change the wisp password.
  ///
  /// Factory-fresh ([currentPassword] null): the op is plaintext, persisted on
  /// write success. Changing an existing password ([currentPassword] set): the
  /// op is sealed under the entered current password, and the new password is
  /// persisted ONLY after the wisp confirms acceptance by advancing `opSeq`.
  /// Returns true on success; false when the current password was wrong (the
  /// store and cache are left untouched).
  Future<bool> setPassword(String newPassword, {String? currentPassword}) async {
    final mac = state.value?.wispMac;
    if (currentPassword == null) {
      try {
        await _repo.setPassword(newPassword);
      } catch (e, st) {
        debugPrint('WispNotifier.setPassword() failed: $e\n$st');
        rethrow;
      }
      _cachedPassword = newPassword;
      _repo.updatePassword(newPassword);
      if (mac != null) await _store.save(mac, newPassword);
      return true;
    }
    final ok = await _sendVerifiedPasswordOp(
      currentGuess: currentPassword,
      sendOp: () => _repo.setPassword(newPassword),
    );
    if (!ok) return false;
    _cachedPassword = newPassword;
    _repo.updatePassword(newPassword);
    if (mac != null) await _store.save(mac, newPassword);
    return true;
  }

  /// Remove the wisp password. The clear op is sealed under [currentPassword]
  /// and only persisted once the wisp confirms acceptance via an `opSeq`
  /// advance. Returns true on success; false when the current password was
  /// wrong (store and cache untouched).
  Future<bool> clearPassword(String currentPassword) async {
    final mac = state.value?.wispMac;
    final ok = await _sendVerifiedPasswordOp(
      currentGuess: currentPassword,
      sendOp: () => _repo.setPassword(''),
    );
    if (!ok) return false;
    _cachedPassword = null;
    _repo.updatePassword(null);
    if (mac != null) await _store.clear(mac);
    return true;
  }

  /// How long to wait for the wisp's `opSeq` to advance after a sealed
  /// password op. A wrong current password fails the seal on the wisp, so no
  /// advance arrives and the window elapses. Sized for `opSeq` arriving only
  /// through a config read (status burst, config, notify, section read) with
  /// about two lost frames on the way.
  static const Duration _opConfirmTimeout = Duration(seconds: 10);

  /// Seal [sendOp] under [currentGuess] and wait for the wisp to confirm it
  /// applied by advancing `opSeq`. Restores the previously-cached password on
  /// failure so a wrong guess doesn't strand the repo on a bad secret.
  Future<bool> _sendVerifiedPasswordOp({
    required String currentGuess,
    required Future<void> Function() sendOp,
  }) async {
    // opSeq rides the config: refresh it from the section first, waiting out
    // any read in flight, so the baseline is the wisp's current value. For a
    // split status nothing else carries it, so without a fresh read there is
    // no baseline, and a placeholder 0 or a stale held value would let a
    // later opSeq confirm a rejected change.
    final cur = state.value;
    WispConfig? fresh;
    if (cur != null && _repo.wispSectionsSupported) {
      await _awaitReadsIdle();
      fresh = await _readConfigSection(state.value ?? cur);
    }
    final now = state.value;
    if (now != null && now.configSplit && fresh == null) {
      throw StateError('wisp settings not read; opSeq baseline unknown');
    }
    final baseline = now?.opSeq ?? 0;
    final prevCached = _cachedPassword;
    // Watch for the confirming status before sending so a fast echo can't slip
    // through between the write and the listen.
    final confirmed = _awaitOpSeqAdvance(baseline);
    _repo.updatePassword(currentGuess.isEmpty ? null : currentGuess);
    try {
      await sendOp();
    } catch (e, st) {
      debugPrint('WispNotifier verified password op send failed: $e\n$st');
      _repo.updatePassword(prevCached);
      unawaited(confirmed.catchError((_) => false));
      rethrow;
    }
    try {
      await _repo.pollStatus();
    } catch (_) {}
    final ok = await confirmed;
    if (!ok) _repo.updatePassword(prevCached);
    return ok;
  }

  /// Resolve true once a wisp status arrives whose `opSeq` advances past
  /// [baseline], or false when [_opConfirmTimeout] elapses first. A reboot
  /// resets `opSeq` to 0, so only a strict advance counts as confirmation.
  Future<bool> _awaitOpSeqAdvance(int baseline) {
    return _opSeqs.stream
        .firstWhere((seq) => seq > baseline)
        .timeout(_opConfirmTimeout)
        .then((_) => true)
        .catchError((_) => false);
  }

  /// Inject a known password into the in-memory cache and repository,
  /// and persist it. Called when the user enters the password via the UI
  /// or from tests.
  Future<void> cachePassword(String wispMac, String password) async {
    _cachedPassword = password;
    _repo.updatePassword(password);
    await _store.save(wispMac, password);
  }

  /// Rate limit for [pollStatus]: screen re-opens inside this window skip
  /// the write (the wisp coalesces on its side too).
  static const Duration _statusPollMinInterval = Duration(seconds: 4);

  /// Ask the wisp to re-broadcast its status now. Fired on wisp-screen
  /// open so a stale relay cache refreshes without waiting for the 30 s
  /// heartbeat. Failures are swallowed: the heartbeat covers it.
  Future<void> pollStatus() async {
    final now = DateTime.now();
    final last = _lastStatusPollAt;
    if (last != null && now.difference(last) < _statusPollMinInterval) return;
    _lastStatusPollAt = now;
    try {
      await _repo.pollStatus();
    } catch (e) {
      debugPrint('WispNotifier.pollStatus failed: $e');
    }
  }

  /// Ask the wisp to re-broadcast its wispConfig now, so the lamp's cached
  /// copy (and the settings forms) refresh on screen open. Same rate limit
  /// as [pollStatus]; failures are swallowed.
  Future<void> pollConfig() async {
    final now = DateTime.now();
    final last = _lastConfigPollAt;
    if (last != null && now.difference(last) < _statusPollMinInterval) return;
    _lastConfigPollAt = now;
    try {
      await _repo.pollConfig();
    } catch (e) {
      debugPrint('WispNotifier.pollConfig failed: $e');
    }
  }

  /// Shuffle: tell the wisp to bump its seed and re-roll per-lamp color
  /// assignments. The updated seed rides back in the next wispStatus so
  /// the app preview re-rolls in lock-step without optimistic state here.
  Future<void> shuffle() async {
    _shuffleSnapshot = Map.of(_livePaint);
    final held = state.value;
    _shuffleSeedAtTap =
        held != null && held.configKnown ? held.shuffleSeed : null;
    _shuffleSeedMoved = _shuffleSeedAtTap == null;
    _colorsRecalculating = true;
    _recalcFallbackTimer?.cancel();
    _recalcFallbackTimer = Timer(_recalcFallback, () {
      if (_disposed) return;
      _colorsRecalculating = false;
      _shuffleSnapshot = null;
      _bumpState();
    });
    _bumpState();
    try {
      await _repo.shuffle();
    } catch (e, st) {
      debugPrint('WispNotifier.shuffle() failed: $e\n$st');
      rethrow;
    }
    if (_disposed) return;
    // Bypass the notify throttle so the re-rolled colors are caught as soon as
    // they reach CHAR_WISP_CLAIMS.
    _lastClaimsReadAt = null;
    unawaited(_loadClaims());
  }

  /// Configure the wisp LED strip byte order and pixel count. Optimistically
  /// reflects in local state until the wisp's settings come back, at the
  /// latest when the app reads them back a few seconds after the write.
  Future<void> setLedStrip(String ledType, int pixelCount) async {
    final cur = state.value ?? WispStatus.empty;
    state = AsyncData(cur.copyWith(ledType: ledType, pixelCount: pixelCount));
    _config = _config?.copyWith(ledType: ledType, pixelCount: pixelCount);
    try {
      await _repo.setLedStrip(ledType, pixelCount);
    } catch (e, st) {
      debugPrint('WispNotifier.setLedStrip write failed: $e\n$st');
    }
    _readBackAfterWrite();
  }

  /// Debounce slider drags to one write per [_driftDebounce] window.
  void setDrift(int intervalMs, int fadePct) {
    _pendingDrift = (intervalMs, fadePct);
    _config = _config?.copyWith(
      driftIntervalMs: intervalMs,
      driftFadePct: fadePct,
    );
    _driftWriteTimer?.cancel();
    _driftWriteTimer = Timer(_driftDebounce, () => unawaited(_flushDrift()));
  }

  /// Call on slider release so the final value lands without waiting for the
  /// debounce window.
  void flushDrift() {
    _driftWriteTimer?.cancel();
    _driftWriteTimer = null;
    unawaited(_flushDrift());
  }

  Future<void> _flushDrift() async {
    final pending = _pendingDrift;
    if (pending == null) return;
    _pendingDrift = null;
    try {
      await _repo.setDrift(pending.$1, pending.$2);
    } catch (e, st) {
      debugPrint('WispNotifier.setDrift write failed: $e\n$st');
    }
    _readBackAfterWrite();
  }

  /// Set the space-brightness factor (0..100). Optimistically reflects in
  /// local state so the slider tracks the drag, then debounces the BLE write
  /// at [_brightnessDebounce] to bound NVS wear. The wisp's settings replace
  /// the value once they come back, at the latest when the app reads them
  /// back a few seconds after the write.
  void setBrightness(int pct) {
    final cur = state.value ?? WispStatus.empty;
    state = AsyncData(cur.copyWith(brightness: pct));
    _config = _config?.copyWith(brightness: pct);
    _pendingBrightness = pct;
    _brightnessWriteTimer?.cancel();
    _brightnessWriteTimer =
        Timer(_brightnessDebounce, () => unawaited(_flushBrightness()));
  }

  /// Call on slider release so the final value lands without waiting for the
  /// debounce window.
  void flushBrightness() {
    _brightnessWriteTimer?.cancel();
    _brightnessWriteTimer = null;
    unawaited(_flushBrightness());
  }

  Future<void> _flushBrightness() async {
    final pending = _pendingBrightness;
    if (pending == null) return;
    _pendingBrightness = null;
    try {
      await _repo.setBrightness(pending);
    } catch (e, st) {
      debugPrint('WispNotifier.setBrightness write failed: $e\n$st');
    }
    _readBackAfterWrite();
  }

  /// Set how lamps take colours from the palette, confirmed as
  /// [_sendConfigPick] describes, on the `swatchesSeq` echo.
  Future<void> setPaletteStyle(PaletteStyle style) {
    final mac = state.value?.wispMac;
    return _sendStyle(style, mac == null ? null : _mintSeq(_swatchesSeqs[mac]));
  }

  // The picked wisp applied the pick, then echoed the seq of a pick this phone
  // superseded, so a late copy of that pick landed after it. Send it again.
  Future<void> _reassertStyle() async {
    final style = _stylePick.value;
    if (style == null || state.value?.wispMac != _stylePick.mac) return;
    try {
      await _sendStyle(style, _stylePick.seq);
    } catch (e) {
      debugPrint('[wisp_notifier] palette style re-send failed: $e');
    }
  }

  Future<void> _sendStyle(PaletteStyle style, int? seq) => _sendConfigPick(
        pick: _stylePick,
        value: style,
        seq: seq,
        echoed: (mac) => _swatchesSeqs[mac] ?? 0,
        shows: (c) => c.paletteStyle == style,
        send: (seq) =>
            _repo.setSwatches(style == PaletteStyle.swatches, seq: seq),
      );

  /// Set which OSC sender the wisp listens to, keeping the Maestro slot and
  /// Custom address, confirmed as [_sendConfigPick] describes. A slot or
  /// Custom address still confirming rides along. [OscMode.custom] sends the
  /// Custom address shown with it, and throws [ArgumentError], sending
  /// nothing, while none the wisp takes is shown.
  Future<void> setOscMode(OscMode mode) {
    if (mode == OscMode.custom) {
      return setCustomOscAddress(state.value?.oscAddr ?? '');
    }
    final held = _oscPick.heldFor(state.value?.wispMac);
    return _sendOsc((mode: mode, slot: held?.slot, address: held?.address));
  }

  /// Listen to the Maestro on palette [slot], confirmed as [_sendConfigPick]
  /// describes. A Custom address still confirming rides along.
  Future<void> setMaestroSlot(int slot) => _sendOsc((
        mode: OscMode.maestro,
        slot: slot,
        address: _oscPick.heldFor(state.value?.wispMac)?.address,
      ));

  /// Listen to OSC on [address] in Custom, mode and address in one op,
  /// confirmed as [_sendConfigPick] describes. A slot still confirming rides
  /// along. Throws [ArgumentError], sending nothing, for an address the wisp's
  /// rule refuses.
  Future<void> setCustomOscAddress(String address) {
    if (!oscCustomAddressValid(address)) {
      return Future.error(ArgumentError.value(address, 'address'));
    }
    final slot = _oscPick.heldFor(state.value?.wispMac)?.slot;
    return _sendOsc((mode: OscMode.custom, slot: slot, address: address));
  }

  Future<void> _sendOsc(_OscPick osc) => _sendConfigPick(
        pick: _oscPick,
        value: osc,
        shows: (c) =>
            c.oscMode == osc.mode &&
            (osc.slot == null || c.oscSlot == osc.slot) &&
            (osc.address == null || c.oscAddr == osc.address),
        send: (_) =>
            _repo.setOsc(osc.mode, slot: osc.slot, address: osc.address),
      );

  /// Send a setting the wisp echoes in its config, and, given a [seq], also
  /// in its status as [echoed] reads it. [value] shows at once and holds,
  /// over every status and any config read still showing the old setting,
  /// until confirmed, resending on a miss. A status from this wisp echoing
  /// [seq] confirms it, and [value] then keeps showing while this wisp's
  /// status echoes [seq]. Until this wisp's status echoes some seq, a config
  /// the lamp cached after the send that [shows] it from this wisp confirms
  /// it too. A read of a config cached before the send never confirms, since
  /// an earlier pick may still land after it. A pick the wisp's held config
  /// already [shows] at the send never confirms on a config, since no config
  /// of its own need follow. Without its echo it resends for the whole budget,
  /// covering a late earlier pick, and then stands if the held config still
  /// shows it. A pick whose attempts all go unconfirmed stands if the held
  /// config shows it by then, else rolls back to the held setting and throws.
  /// A newer pick on the same [pick] supersedes this one, which then stops
  /// resending and returns. Once a status comes from another wisp, adopted or
  /// held off by the source-write guard, it stops resending, since the lamp
  /// would relay the op to that wisp, and counts as unconfirmed.
  Future<void> _sendConfigPick<T extends Object>({
    required _ConfigPick<T> pick,
    required T value,
    required bool Function(WispConfig config) shows,
    required Future<void> Function(int? seq) send,
    int? seq,
    int Function(String mac)? echoed,
  }) async {
    final cur = state.value;
    final mac = cur?.wispMac;
    if (cur == null || mac == null) throw StateError('no wisp shown');
    if (pick.confirming && pick.value == value && pick.mac == mac) return;
    final sentAfter = cur.configLastSeenMs;
    final heldAtSend = _configMac == mac ? _config : null;
    final pickBack = heldAtSend != null && shows(heldAtSend);
    final epoch = ++pick.epoch;
    pick.start(value, mac, seq);
    state = AsyncData(_withHeldConfig(cur));
    final echoesSeq = seq == null || echoed == null
        ? null
        : () => _incoming.stream
            .firstWhere((s) => s.wispMac == mac && echoed(mac) == seq)
            .timeout(debugConfigConfirmWindow)
            .then((_) => true)
            .catchError((_) => false);
    final landed = await _sendConfirmed(
      send: () async {
        await send(seq);
        _readBackAfterWrite();
      },
      confirm: () {
        final byConfig = pickBack
            ? Future<bool>.delayed(debugConfigConfirmWindow, () => false)
            : _confirmConfigRead(
                mac,
                sentAfter,
                (c) => shows(c) && (echoed == null || echoed(mac) == 0),
              );
        return echoesSeq == null
            ? byConfig
            : _eitherTrue(echoesSeq(), byConfig);
      },
      isSuperseded: () => pick.epoch != epoch || _statusMac != mac,
    );
    if (_disposed || pick.epoch != epoch) return;
    pick.confirming = false;
    pick.landed = landed;
    final held = _configMac == mac ? _config : null;
    final now = state.value;
    if (now != null) state = AsyncData(_withHeldConfig(now));
    if (!landed && (held == null || !shows(held))) {
      throw Exception('wisp setting $value not confirmed');
    }
  }

  /// Resolve true once [a] or [b] does, else false once both resolve false.
  static Future<bool> _eitherTrue(Future<bool> a, Future<bool> b) {
    final out = Completer<bool>();
    var misses = 0;
    void settle(bool ok) {
      if (out.isCompleted) return;
      if (ok || ++misses == 2) out.complete(ok);
    }

    a.then(settle);
    b.then(settle);
    return out.future;
  }

  /// Resolve true once a read for [mac] of a config the lamp stamped other
  /// than [sentAfter] [shows] the setting, or false when
  /// [debugConfigConfirmWindow] elapses first.
  Future<bool> _confirmConfigRead(
    String mac,
    int? sentAfter,
    bool Function(WispConfig config) shows,
  ) {
    return _configReads.stream
        .firstWhere(
            (r) => r.mac == mac && r.stamp != sentAfter && shows(r.config))
        .timeout(debugConfigConfirmWindow)
        .then((_) => true)
        .catchError((_) => false);
  }

  /// Set the wisp source mode (Off / Manual / Osc).
  /// Optimistically reflects in local state so the pill picker doesn't
  /// lag the tap, then resends until the wisp's wispStatus echoes the mode
  /// back (the op can be dropped at the BLE write or the mesh relay).
  /// Throws when every attempt goes unconfirmed so the caller can surface it;
  /// rolls the optimistic state back first.
  ///
  /// Arms the source-write guard so stale wispStatus echoes from the
  /// relay lamp between the BLE write and the wisp's triggerOnChange
  /// response don't flip the picker back. See [_sourceWriteGuard].
  Future<void> setSource(WispSourceMode mode) async {
    // An op for this exact mode is already optimistically applied and
    // resending on its own confirm budget. Re-issuing spawns a second loop
    // whose stale `prev` snapshot can clobber the newer optimistic state on
    // rollback. A different mode still supersedes via the epoch path below.
    if (_pendingSourceMode == mode) return;
    final prev = state;
    final cur = state.value ?? WispStatus.empty;
    debugPrint(
      '[wisp_notifier] setSource lamp=$lampId mode=$mode '
      'cur.wispMac=${cur.wispMac} cur.present=${cur.present} '
      'fellBackToEmpty=${state.value == null}',
    );
    state = AsyncData(cur.copyWith(source: mode));
    _pendingSourceMode = mode;
    _pendingSourceUntil = DateTime.now().add(_sourceWriteGuard);
    final epoch = ++_setSourceEpoch;

    final landed = await _sendConfirmed(
      send: () => _repo.setSource(mode),
      confirm: () => _confirmSourceLanded(mode),
      isSuperseded: () => _setSourceEpoch != epoch,
    );
    if (_disposed) return;
    // The confirming echo already released the guard and adopted the status.
    if (landed) return;
    // A newer setSource took over while this one retried; leave its guard.
    if (_pendingSourceMode != mode) return;

    // Roll optimistic state back and drop the guard so ground truth shows.
    _pendingSourceMode = null;
    _pendingSourceUntil = null;
    state = _withPending(prev);
    throw Exception('wisp setSource($mode) not confirmed');
  }

  /// [snapshot] with the held config and the settings still confirming laid
  /// over it, so restoring a snapshot never drops a newer pick.
  AsyncValue<WispStatus> _withPending(AsyncValue<WispStatus> snapshot) {
    final s = snapshot.value;
    return s == null ? snapshot : AsyncData(_withHeldConfig(s));
  }

  /// Resolve true once a wispStatus arrives whose `source` matches [mode]
  /// (the wisp applied and re-broadcast the change), or false when
  /// [_sourceConfirmTimeout] elapses. Every wispStatus carries `source`.
  Future<bool> _confirmSourceLanded(WispSourceMode mode) {
    return _incoming.stream
        .firstWhere((s) => s.present && s.source == mode)
        .timeout(_sourceConfirmTimeout)
        .then((_) => true)
        .catchError((_) => false);
  }

  /// Send an op, then wait for [confirm] to resolve true within its own
  /// timeout, resending up to [_writeConfirmAttempts] on a miss. [confirm]
  /// is armed before [send] each attempt so a fast echo isn't missed.
  /// Returns true once confirmed, a confirm that lands before [send] reports
  /// an error included, and false when every attempt goes unconfirmed.
  /// [isSuperseded], when supplied and true at the top of an attempt, stops
  /// resending immediately and returns false. A newer op owns the state or
  /// the op became moot, so a resend from this loop must not reach the wisp.
  Future<bool> _sendConfirmed({
    required Future<void> Function() send,
    required Future<bool> Function() confirm,
    bool Function()? isSuperseded,
  }) async {
    for (var attempt = 0;
        attempt < _writeConfirmAttempts && !_disposed;
        attempt++) {
      if (isSuperseded != null && isSuperseded()) return false;
      var landed = false;
      Future<bool>? confirmed;
      try {
        confirmed = confirm().then((ok) => landed = ok);
        await send();
        if (await confirmed) return true;
      } catch (e, st) {
        // A write whose response is lost can still have reached the wisp.
        if (landed) return true;
        debugPrint('WispNotifier confirmed-op attempt failed: $e\n$st');
        if (confirmed != null) {
          unawaited(confirmed.then((_) {}, onError: (_) {}));
        }
      }
    }
    return false;
  }

  /// Apply the [setSource] optimistic-write guard to an incoming
  /// [WispStatus]. Returns null when the status is a stale pre-write
  /// echo that the caller must drop whole; otherwise returns the status
  /// to adopt. The guard releases (and lets the status through) when the
  /// wisp confirms (incoming.source == pending) or the fallback window
  /// expires.
  WispStatus? _applySourceWriteGuard(WispStatus incoming) {
    if (_pendingSourceMode == null) return incoming;
    if (_isStaleSourceEcho(incoming)) return null;
    _pendingSourceMode = null;
    _pendingSourceUntil = null;
    return incoming;
  }

  /// Whether [status] is a pre-write echo the source-write guard drops. That
  /// is a [setSource] pending inside its window and a [status] reporting
  /// another source.
  bool _isStaleSourceEcho(WispStatus status) {
    final pendingMode = _pendingSourceMode;
    final until = _pendingSourceUntil;
    return pendingMode != null &&
        until != null &&
        !DateTime.now().isAfter(until) &&
        status.source != pendingMode;
  }

  // Each helper emits a fresh draft list so the provider's watchers rebuild.
  // Editing is local preview only; the draft reaches the wisp on an explicit
  // [setManualPalette] (Save), never per edit.

  /// Replace the whole draft palette in one shot (the color-stops editor
  /// streams the full list per edit). Keeps the first
  /// [WispRepository.kManualPaletteMaxColors].
  void setManualPaletteDraft(List<LampColor> colors) {
    final capped =
        colors.take(WispRepository.kManualPaletteMaxColors).toList();
    if (_palettesEqual(_draft, capped)) return;
    _setDraft(capped);
  }

  /// The most colours the app adds to a Manual palette, below the wisp's
  /// [WispRepository.kManualPaletteMaxColors]. A palette the wisp already
  /// holds above it stays whole: it can shrink but never grow.
  static const int kManualPaletteAddMax = 8;

  /// Append a swatch to the draft. Ignored once the draft holds
  /// [kManualPaletteAddMax], so the UI's `+` button can be permissive.
  void appendManualPaletteColor(LampColor color) {
    final draft = _draft;
    if (draft.length >= kManualPaletteAddMax) return;
    _setDraft([...draft, color]);
  }

  /// Replace the swatch at [index]. No-op if [index] is out of range.
  void updateManualPaletteColor(int index, LampColor color) {
    final draft = _draft;
    if (index < 0 || index >= draft.length) return;
    if (draft[index] == color) return;
    final next = List<LampColor>.from(draft);
    next[index] = color;
    _setDraft(next);
  }

  /// Remove the swatch at [index] (swipe-to-delete).
  void removeManualPaletteColor(int index) {
    final draft = _draft;
    if (index < 0 || index >= draft.length) return;
    final next = List<LampColor>.from(draft);
    next.removeAt(index);
    _setDraft(next);
  }

  /// Drag-to-reorder. Standard "move item at [oldIndex] to [newIndex]"
  /// semantics -- newIndex is the index in the list AFTER removal.
  void reorderManualPaletteColor(int oldIndex, int newIndex) {
    final draft = _draft;
    if (oldIndex < 0 || oldIndex >= draft.length) return;
    final next = List<LampColor>.from(draft);
    final item = next.removeAt(oldIndex);
    final clampedNew = newIndex.clamp(0, next.length);
    next.insert(clampedNew, item);
    if (_palettesEqual(next, draft)) return;
    _setDraft(next);
  }

  /// Commit the draft palette to the wisp (explicit Save). Updates the saved
  /// snapshot so [manualPaletteDirty] goes back to false once the wisp confirms
  /// it stored the palette. Sends once and awaits the confirm/retry loop; sets
  /// [manualPaletteWriteFailed] and throws when it can't be confirmed. The Save
  /// caller fires this without awaiting the confirm, so the throw is swallowed
  /// and the failure surfaces via the flag. A later save supersedes this one,
  /// which then stops resending and returns without touching the saved
  /// snapshot. The op carries a `seq`, the same on every resend, and confirms
  /// on its echo whatever the wisp's source mode.
  /// While [paletteLoading], or with no wisp shown, it sends nothing, sets the
  /// flag and throws, and a save in flight sends no further copy once the
  /// palette has gone unknown, even if it is known again by the next resend.
  /// Otherwise a save across a display switch or a reconnect would write over
  /// a palette the app has not read.
  Future<void> setManualPalette() async {
    final wispMac = state.value?.wispMac;
    if (paletteLoading || wispMac == null) {
      _manualPaletteWriteFailed = true;
      _bumpState();
      throw StateError('wisp palette not read');
    }
    final losses = _paletteLosses;
    final committed = List<LampColor>.from(_draft);
    final epoch = ++_paletteSaveEpoch;
    final seq = _mintSeq(_manualSeqs[wispMac]);
    final expected = WispRepository.sentManualId(committed, seq: seq);
    // The echo is this save landing whenever it is heard, even when its new
    // palette id has moved the losses count.
    var echoed = false;
    final echoes = _incoming.stream.listen((s) {
      if (_echoes(s, wispMac, seq, expected)) echoed = true;
    });
    final bool ok;
    try {
      ok = await _sendConfirmed(
            send: () => _repo.setManualPalette(committed, seq: seq),
            confirm: () => _confirmPaletteEcho(wispMac, seq, expected),
            isSuperseded: () =>
                _paletteSaveEpoch != epoch ||
                echoed ||
                _paletteLosses != losses,
          ) ||
          echoed;
    } finally {
      unawaited(echoes.cancel());
    }
    if (_disposed || _paletteSaveEpoch != epoch) return;
    // Before the write's ack, this wisp may have stated another palette, or
    // the lamp may have moved on to another wisp.
    _applyPaletteConfirm(committed, ok, wispMac,
        known: _heardInFull(wispMac) && _manualIds[wispMac] == expected);
    if (!ok) throw Exception('wisp manual palette write not confirmed');
  }

  // Steps from a random start through 1..65535 and skips [echoed], the seq
  // the wisp echoes now for this op. A status already carrying it would
  // confirm an op the wisp never applied.
  int _mintSeq(int? echoed) {
    final last = _lastSeq;
    var seq = last == null ? debugSeqStart() : last % _seqMax + 1;
    if (seq == echoed) seq = seq % _seqMax + 1;
    _lastSeq = seq;
    return seq;
  }

  /// Resolve true once a status from [wispMac] echoes [seq] with [manualId]
  /// as its palette, emitted after the wisp stored this save, or false when
  /// [_sourceConfirmTimeout] elapses. Its source mode does not matter: the
  /// wisp stores the palette in any mode.
  Future<bool> _confirmPaletteEcho(String wispMac, int seq, String manualId) {
    return _incoming.stream
        .firstWhere((s) => _echoes(s, wispMac, seq, manualId))
        .timeout(_sourceConfirmTimeout)
        .then((_) => true)
        .catchError((_) => false);
  }

  static bool _echoes(WispStatus s, String wispMac, int seq, String manualId) =>
      s.wispMac == wispMac && s.manualSeq == seq && s.manualId == manualId;

  void _applyPaletteConfirm(
    List<LampColor> committed,
    bool ok,
    String? wispMac, {
    required bool known,
  }) {
    if (ok) {
      _setSaved(committed);
      _currentPaletteKnown = known;
      _paletteMac = wispMac;
      _manualPaletteWriteFailed = false;
    } else {
      _manualPaletteWriteFailed = true;
    }
    _bumpState();
  }

  /// Every emit reaches listeners, an equal status included. The screen reads
  /// state held beside [state] (palette known, write failed, claims, live
  /// paint), so an unchanged status can still carry a change.
  @override
  bool updateShouldNotify(
    AsyncValue<WispStatus> previous,
    AsyncValue<WispStatus> next,
  ) =>
      true;

  /// Re-emit the held [WispStatus] to nudge consumers of the field-backed
  /// claims / livePaint snapshot after an out-of-band update.
  void _bumpState() {
    if (_disposed) return;
    final hadValue = state.value != null;
    final cur = state.value ?? WispStatus.empty;
    state = AsyncData(cur);
    debugPrint(
      '[wisp_notifier] _bumpState lamp=$lampId hadValue=$hadValue '
      'wispMac=${cur.wispMac} present=${cur.present}',
    );
  }

}

/// An OSC sender pick. A null [slot] or [address] keeps the wisp's stored
/// Maestro slot or Custom address.
typedef _OscPick = ({OscMode mode, int? slot, String? address});

/// The latest wisp setting picked, the wisp it went to and the op's [seq].
/// Laid over every status from that wisp while [confirming], so a config read
/// from before the wisp applied it cannot flip the control back, and after
/// while the status echoes [seq]. [epoch] counts picks, so a newer one
/// supersedes.
class _ConfigPick<T extends Object> {
  T? value;
  String? mac;
  int? seq;
  bool confirming = false;
  // Whether the wisp confirmed the pick, so a later echo of an earlier seq
  // can only mean that earlier pick landed after it.
  bool landed = false;
  int epoch = 0;
  // The seqs of this phone's earlier picks.
  final Set<int> _superseded = {};

  void start(T value, String mac, int? seq) {
    final prior = this.seq;
    if (prior != null && prior != seq) _superseded.add(prior);
    this.value = value;
    this.mac = mac;
    this.seq = seq;
    confirming = true;
    landed = false;
  }

  T? heldFor(String? wispMac, [int echoedSeq = 0]) =>
      wispMac != null &&
              wispMac == mac &&
              (confirming || (seq != null && echoedSeq == seq))
          ? value
          : null;

  /// Whether [echoedSeq], from [wispMac]'s status, names an earlier pick that
  /// landed over the confirmed one.
  bool overriddenBy(String? wispMac, int echoedSeq) =>
      landed &&
      seq != null &&
      wispMac == mac &&
      _superseded.contains(echoedSeq);

  void clear() {
    value = null;
    mac = null;
    seq = null;
    confirming = false;
    landed = false;
    _superseded.clear();
  }
}
