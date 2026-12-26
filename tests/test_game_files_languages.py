"""scripts/game_files.py: a whole language's voices missing (FC-17, FC-18 when the game is set to that language) on
synthetic game folders, and the language grouping read from the real reference list (scripts/data). No game data.
usage: python tests/test_game_files_languages.py   (from anywhere)"""
import gzip
import json
import shutil
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'scripts'))
sys.path.insert(0, str(ROOT / 'launcher'))
sys.path.insert(0, str(ROOT / 'tests'))
import game_files as G  # noqa: E402
import audio_samples as A  # noqa: E402  (voice files laid out as real audio)

REAL_LIST = G.MANIFEST


def check(condition, message):
    if not condition:
        print('FAIL:', message)
        sys.exit(1)
    print('PASS:', message)


def write(folder, rel, data):
    path = folder / rel
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


FRENCH = [f'gamedata/audio/lbp3/dialogue/languages/french/line{i:03}.mp3' for i in range(100)] + \
         [f'gamedata/audio/dialogue/french/hub{i:02}.mp3' for i in range(20)]
PORTUGUESE = [f'gamedata/audio/lbp3/dialogue/languages/portuguese/line{i:03}.mp3' for i in range(110)]
GAME = {'base_001.farc': b'base' * 50, 'patch_001.farc': b'patch' * 40,
        'gamedata/audio/dialogue/hub/hub01_eve.mp3': b'english voice',
        'gamedata/audio/german/lbp3_vo_new_ui_ger.fsb': A.fsb5('german menu voices'),
        **{rel: A.mp3(rel) for rel in FRENCH}, **{rel: A.mp3(rel, id3=False) for rel in PORTUGUESE}}

work = Path(tempfile.mkdtemp(prefix='lbppc-languages-'))
try:
    # The real list: which languages have a voice set of their own (the grouping FC-17 relies on).
    if REAL_LIST.is_file():
        with gzip.open(REAL_LIST, 'rt', encoding='utf-8') as f:
            entries = json.load(f)['files']
        totals = {}
        for rel, *_rest in entries:
            language = G.voice_language(rel)
            if language and not G.unused(rel):
                totals[language] = totals.get(language, 0) + 1
        sets = {language: n for language, n in totals.items() if n >= G.LANGUAGE_SET_MIN}
        check(sets == {'French': 2109, 'Portuguese': 1916},
              f'the reference list has voice sets for French (2,109 files) and Portuguese (1,916) only: {sets}')
        check(all(n == 1 for language, n in totals.items() if language not in sets) and len(totals) == 15,
              'every other language has one file (its menu voice bank): a single missing file is no language set')
    else:
        print('SKIP: no reference list in this checkout')

    good = work / 'good'
    for rel, data in GAME.items():
        write(good, rel, data)
    G.MANIFEST = work / 'list.json.gz'
    G.make(good)
    G._LOADED = None

    def copy(name, removes=(), changes=()):
        folder = work / name
        shutil.copytree(good, folder)
        for rel in removes:
            (folder / rel).unlink()
        for rel, data in changes:
            write(folder, rel, data)
        return folder

    def codes(result):
        return [o.code for o in result.outcomes()]

    r = G.check(good)
    check(codes(r) == ['FC-00'] and r.voice_files == {'French': 120, 'Portuguese': 110, 'German': 1},
          'the complete copy passes, its voice files counted per language')

    no_french = copy('no_french', removes=FRENCH)
    r = G.check(no_french)
    check(codes(r) == ['FC-17'] and r.severity == 'warn' and r.ok, 'all French voices missing: a warning (FC-17), '
                                                                      'Set up and the game go on')
    text = r.text(G.english)
    check(text.startswith('Warning (FC-17): French voices are missing from your copy.'),
          f'... said as a warning, not "May crash": {text.splitlines()[0]}')
    check('characters speak English instead' in text and 'copy the game again from your own PS4 or disc' in text,
          '... with what the player hears and where to get them (their own PS4 or disc)')
    check('120' not in text, '... by language, not by a count of files')
    check(r.languages_missing() == ['French'] and 'voices missing as a whole: French, 120 of 120 files' in
          '\n'.join(r.details()), 'the log line names the language and the count (support)')
    check(r.to_dict()['languages_missing'] == ['French'], 'to_dict carries it (report zip)')
    check('FC-17' in r.short(G.english) and '\n' not in r.short(G.english), "the launcher's one-line status")

    r = G.check(no_french, language='2')
    check(codes(r) == ['FC-18'] and r.severity == 'warn', 'the game set to French (2): FC-18')
    check('your game is set to French' in r.text(G.english) and 'game language: French' in '\n'.join(r.details()),
          '... saying so')
    r = G.check(no_french, language='4')
    check(codes(r) == ['FC-17'] and 'set to French' not in r.outcome().text(G.english).split('\n')[0],
          'the game set to German: FC-17, not "your game is set to"')
    for unknown in (None, '', 'auto', '1', '99'):
        r = G.check(no_french, language=unknown)
        check(codes(r) == ['FC-17'] and r.language == '', f'language {unknown!r} (unknown or English): nothing invented')

    r = G.check(copy('most_french', removes=FRENCH[:108]))
    check(codes(r) == ['FC-17'], 'almost all French voices missing (108 of 120, 90%): FC-17')
    r = G.check(copy('some_french', removes=FRENCH[:60]))
    check(codes(r) == ['FC-01'] and r.severity == 'note', 'half the French voices missing: still the note (FC-01)')
    r = G.check(copy('other_french', changes=[(rel, A.mp3('other ' + rel, count=6)) for rel in FRENCH]))
    check(codes(r) == ['FC-01'], 'French voices there but different (other audio): the note (FC-01), not "missing"')

    r = G.check(copy('no_voices', removes=FRENCH + PORTUGUESE))
    check(codes(r) == ['FC-17'] and r.text(G.english).splitlines()[0].endswith(
        'French and Portuguese voices are missing from your copy.'), 'French and Portuguese missing: one FC-17')
    r = G.check(copy('no_voices_pt', removes=FRENCH + PORTUGUESE), language='7')
    check(codes(r) == ['FC-18'] and 'set to Portuguese' in r.text(G.english), '... FC-18 when set to Portuguese (7)')

    r = G.check(copy('no_german', removes=['gamedata/audio/german/lbp3_vo_new_ui_ger.fsb']), language='4')
    check(codes(r) == ['FC-01'], "German's one menu voice file missing: the note (FC-01), not a language set")
    r = G.check(copy('both', removes=FRENCH + ['gamedata/audio/german/lbp3_vo_new_ui_ger.fsb']))
    check(codes(r) == ['FC-17', 'FC-01'] and r.outcomes()[1].files == ['gamedata/audio/german/lbp3_vo_new_ui_ger.fsb'],
          'French set and German file missing: FC-17, then the note for German only')

    # Placeholders: the French files there, the right names and sizes, but not audio (a copy made on a PS4 without the
    # French language pack). What real placeholders hold isn't known: several kinds of filler.
    rng_bytes = A.noise('filler', 1 << 20)
    fillers = {
        'zeros': lambda rel, n: bytes(n),
        'random': lambda rel, n: A.noise(rel, n),
        '0xFF': lambda rel, n: b'\xff' * n,
        'another game file': lambda rel, n: (GAME['base_001.farc'] * (n // 200 + 1))[:n],
        'a real start cut short, then zeros': lambda rel, n: GAME[rel][:60] + bytes(n - 60),
        'noise': lambda rel, n: rng_bytes[:n],
    }
    for kind, make in fillers.items():
        folder = copy(f'fake_{kind}', changes=[(rel, make(rel, len(GAME[rel]))) for rel in FRENCH])
        r = G.check(folder)
        check(codes(r) == ['FC-19'] and r.severity == 'warn' and r.ok and r.languages_placeholder() == ['French'],
              f'French voices there but {kind}: placeholders, a warning (FC-19)')
    text = r.text(G.english)
    check(text.startswith('Warning (FC-19): French voices in your copy are placeholders.') and
          "language pack wasn't installed on the PS4" in text and 'install the language pack on your own PS4' in text,
          '... saying why (the language pack) and what to do')
    check('download' not in text.lower() and 'voices not audio (placeholders) as a whole: French, 120 of 120' in
          '\n'.join(r.details()), '... never where to download; the log line counts them')
    check(r.to_dict()['languages_placeholder'] == ['French'] and r.audio_checked == len(FRENCH) + len(PORTUGUESE) + 1,
          '... in the report zip; every voice file there was read')
    r = G.check(folder, language='2')
    check(codes(r) == ['FC-20'] and 'your game is set to French' in r.text(G.english), 'set to French: FC-20')
    check(codes(G.check(folder, audio=False)) == ['FC-00'], 'audio=False: not read (sizes only)')
    r = G.check(copy('fake_half', changes=[(rel, bytes(len(GAME[rel]))) for rel in FRENCH[:60]]))
    check(codes(r) == ['FC-01'] and 'voice files not audio: French 60' in '\n'.join(r.details()),
          'half the French files placeholders: the note (FC-01), the log says how many')
    r = G.check(copy('fake_and_gone', removes=FRENCH[:70],
                     changes=[(rel, bytes(len(GAME[rel]))) for rel in FRENCH[70:]]))
    check(codes(r) == ['FC-17'], '70 missing and 50 placeholders: missing (FC-17), the larger part')
    r = G.check(copy('gone_and_fake', removes=FRENCH[:40],
                     changes=[(rel, bytes(len(GAME[rel]))) for rel in FRENCH[40:]]))
    check(codes(r) == ['FC-19'], '40 missing and 80 placeholders: placeholders (FC-19)')
    r = G.check(copy('fake_pt', changes=[(rel, A.noise(rel, len(GAME[rel]))) for rel in PORTUGUESE]), language='7')
    check(codes(r) == ['FC-20'] and r.languages_placeholder() == ['Portuguese'],
          'raw-MPEG Portuguese lines replaced by noise: FC-20 when set to Portuguese')

    r = G.check(no_french, strict=True)
    check(not r.ok and codes(r) == ['FC-17'], 'strict mode (support): an error')
    r = G.check(copy('broken', removes=FRENCH + ['base_001.farc']), language='2')
    check(codes(r) == ['FC-06', 'FC-18'] and not r.ok, 'a required file missing too: FC-06 first, FC-18 after')
    check(G.game_language_name('2') == 'French' and G.game_language_name('17') == 'Brazilian Portuguese' and
          G.game_language_name(' 7 ') == 'Portuguese' and not G.game_language_name('18'),
          'game language numbers map to their voice folders (English has none)')
finally:
    G.MANIFEST = REAL_LIST
    G._LOADED = None
    shutil.rmtree(work, ignore_errors=True)
print('All language voice checks passed.')
