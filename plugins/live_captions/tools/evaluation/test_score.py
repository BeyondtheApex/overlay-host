import unittest
from score import errors,tokens,compare

class ScoringTests(unittest.TestCase):
    def test_mixed_boundaries(self):
        self.assertEqual(tokens('这个 GPU 很快，FP16。'),['这','个','gpu','很','快','fp','16'])
    def test_deletion_is_not_substitution(self):
        x=errors('我用 GPU 做推理','我做推理')
        self.assertEqual((x['n'],x['deletions'],x['substitutions'],x['insertions']),(6,2,0,0))
    def test_unknown_annotation_and_empty(self):
        self.assertEqual(errors('[UNK] 你好','')['deletions'],2)
        self.assertEqual(errors('你好','')['empty'],1)
    def test_cer_and_wer(self):
        self.assertEqual(errors('GPU','G','cmn_hans_cn')['deletions'],2)
        self.assertEqual(errors('one two','one three','en_us')['substitutions'],1)

if __name__=='__main__':unittest.main()
