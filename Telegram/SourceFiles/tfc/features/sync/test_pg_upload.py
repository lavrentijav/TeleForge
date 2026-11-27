"""Offline regression test; run with Python 3 and a C++ compiler on PATH."""

import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest


class PgUploadTest(unittest.TestCase):
    def test_embedding_failure_reaches_upload_status_and_error(self):
        source = Path(__file__).with_name('teleforge_sync_pg.cpp').read_text(
            encoding='utf-8')
        upload = source.split('void RunPgUpload(', 1)[1]
        upload = upload.split('void RunPgDownload(', 1)[0]
        block = re.search(r'if \(ok\)\s*\{\s*ok\s*=\s*UploadEmbeddings\([^;]+;\s*\}', upload)
        self.assertIsNotNone(block, 'missing embedding upload branch')
        program = '''
#include <string>

bool UploadEmbeddings(int, int, int, int, std::string &error) {
    error = "synthetic embedding write failure";
    return false;
}

int main() {
    const auto conn = 0, tenantId = 0, embeddings = 0, syncKey = 0;
    auto error = std::string();
    auto ok = true;
''' + block.group() + '''
    return !ok && error == "synthetic embedding write failure" ? 0 : 1;
}
'''
        with tempfile.TemporaryDirectory() as folder:
            source_path = Path(folder) / 'test.cpp'
            binary = Path(folder) / 'test.exe'
            source_path.write_text(program, encoding='utf-8')
            subprocess.run([os.environ.get('CXX', 'c++'), str(source_path),
                            '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    unittest.main()
