import re, importlib.util, pathlib, unittest, os, hashlib, tempfile, subprocess, sys
ROOT=pathlib.Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('prepare',ROOT/'prepare_offline_html.py');m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
SOURCE=pathlib.Path(os.environ['STSYNC_UPSTREAM_TREE'])/'public/index.html'
DATA=SOURCE.read_bytes()
class HTML(unittest.TestCase):
 def test_input_git_identity(self):
  self.assertEqual(hashlib.sha1(b'blob '+str(len(DATA)).encode()+b'\0'+DATA).hexdigest(),m.INPUT_GIT_BLOB)
 def test_exact_roots(self):
  result=m.transform(DATA)
  self.assertEqual(result.count(b'<script type="module"'),1)
  self.assertIn(b'scripts/stsync-offline-entry.js',result)
  self.assertEqual(DATA.count(b'<script type="module"'),5)
 def test_input_fence_precedes_all_original_classic_and_inline_scripts(self):
  result=m.transform(DATA)
  fence=b'<script src="scripts/stsync-input-fence-early.js"></script>'
  self.assertEqual(result.count(fence),1)
  self.assertLess(result.index(b'<base href="/">'),result.index(fence))
  original=re.findall(rb'<script(?![^>]*type="module")[\s\S]*?</script>',DATA)
  candidate=re.findall(rb'<script(?![^>]*type="module")[\s\S]*?</script>',result)
  self.assertEqual(candidate,[fence]+original)
 def test_modified_rejected(self):
  with self.assertRaisesRegex(ValueError,'digest'):m.transform(DATA+b' ')
 def test_production_unchanged(self):
  m.transform(DATA)
  self.assertEqual(SOURCE.read_bytes(),DATA)
 def test_cli_preserves_existing_output(self):
  with tempfile.TemporaryDirectory() as directory:
   target=pathlib.Path(directory)/'index.html';target.write_bytes(b'keep')
   completed=subprocess.run([sys.executable,str(ROOT/'prepare_offline_html.py'),str(SOURCE),str(target)],capture_output=True)
   self.assertNotEqual(completed.returncode,0);self.assertEqual(target.read_bytes(),b'keep')
 def test_cli_refuses_input_symlink(self):
  with tempfile.TemporaryDirectory() as directory:
   source=pathlib.Path(directory)/'source.html';source.symlink_to(SOURCE.resolve());target=pathlib.Path(directory)/'new.html'
   completed=subprocess.run([sys.executable,str(ROOT/'prepare_offline_html.py'),str(source),str(target)],capture_output=True)
   self.assertNotEqual(completed.returncode,0);self.assertFalse(target.exists())
if __name__=='__main__':unittest.main()
