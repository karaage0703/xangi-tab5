import sqlite3

import pytest

from bridge import Bridge
from ime import JapaneseInput, to_kana


@pytest.mark.parametrize(('raw', 'expected'), [
    ('nihongo', 'にほんご'), ('konnichiha', 'こんにちは'), ('konnya', 'こんにゃ'),
    ('nyuuryoku', 'にゅうりょく'), ('gakkou', 'がっこう'), ("kan'i", 'かんい'),
    ('shashin', 'しゃしん'), ('kitte', 'きって'), ('shinbun', 'しんぶん'),
    ('kya', 'きゃ'), ('fa', 'ふぁ'), ('ltsu', 'っ'), ('koreha,tesuto.', 'これは、てすと。'),
])
def test_romaji(raw, expected):
    assert to_kana(raw, final=True) == expected


def test_pending_romaji():
    assert to_kana('ny') == 'ny'
    assert to_kana('n') == 'n'
    assert to_kana('n', final=True) == 'ん'


def test_dictionary_and_bridge_are_local(tmp_path):
    path = tmp_path / 'words.db'
    with sqlite3.connect(path) as db:
        db.execute('CREATE TABLE words (reading TEXT, word TEXT, cost INTEGER)')
        db.executemany('INSERT INTO words VALUES(?,?,?)', [('にほんご', '日本語', 1), ('にほんご', '日本語', 2)])
    ime = JapaneseInput(path)
    assert ime.convert('nihongo')['candidates'] == ['日本語', 'にほんご', 'ニホンゴ']
    sent = []
    bridge = Bridge(object(), sent.append, ime=ime)
    bridge.handle({'type': 'ime', 'id': 'i1', 'text': 'nihongo'})
    assert sent[-1]['type'] == 'ime' and sent[-1]['reading'] == 'にほんご'
    assert bridge.worker is None and not bridge.busy.locked()
    bridge.handle({'type': 'ime', 'id': 'bad', 'text': 'a' * 97})
    bridge.handle({'type': 'ime', 'id': 'bad', 'text': []})
    assert len(sent) == 1


def test_missing_dictionary_keeps_kana(tmp_path):
    result = JapaneseInput(tmp_path / 'missing').convert('nihongo')
    assert result['candidates'] == ['にほんご', 'ニホンゴ']
    assert not result['dictionary']
