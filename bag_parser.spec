# -*- mode: python ; coding: utf-8 -*-

import os

from PyInstaller.depend import bindepend

PROJECT_DIR = SPECPATH
SRC_DIR = os.path.join(PROJECT_DIR, "src")

EXCLUDES = [
    # GUI / 图形（保留 PyQt5，排除其他）
    "PySide2", "PySide6", "PyQt6", "PyQt6_sip",
    "customtkinter", "ttkbootstrap", "darkdetect",
    "PyGObject", "pycairo", "PyICU", "PyOpenGL",
    "matplotlib", "matplotlib_inline", "cycler", "kiwisolver",

    # ROS GUI 工具
    "rviz", "rqt_action", "rqt_bag", "rqt_bag_plugins", "rqt_console",
    "rqt_dep", "rqt_graph", "rqt_gui", "rqt_gui_py", "rqt_image_view",
    "rqt_launch", "rqt_logger_level", "rqt_moveit", "rqt_msg",
    "rqt_nav_view", "rqt_plot", "rqt_pose_view", "rqt_publisher",
    "rqt_py_common", "rqt_py_console", "rqt_reconfigure",
    "rqt_robot_dashboard", "rqt_robot_monitor", "rqt_robot_steering",
    "rqt_runtime_monitor", "rqt_rviz", "rqt_service_caller", "rqt_shell",
    "rqt_srv", "rqt_tf_tree", "rqt_top", "rqt_topic", "rqt_web",
    "qt_dotgraph", "qt_gui", "qt_gui_cpp", "qt_gui_py_common",
    "python_qt_binding", "joint_state_publisher",
    "joint_state_publisher_gui", "nicegui", "vbuild",

    # Jupyter / IPython
    "jupyter", "jupyter_client", "jupyter_console", "jupyter_core",
    "jupyter_events", "jupyter_lsp", "jupyter_server",
    "jupyter_server_terminals", "jupyterlab", "jupyterlab_pygments",
    "jupyterlab_server", "jupyterlab_widgets", "notebook",
    "notebook_shim", "nbclient", "nbconvert", "nbformat", "nbclassic",
    "ipykernel", "ipython", "ipywidgets", "widgetsnbextension",
    "traitlets", "jedi", "parso", "pickleshare", "backcall",
    "stack_data", "debugpy", "pyzmq", "terminado", "Send2Trash",
    "argon2_cffi", "argon2_cffi_bindings", "prometheus_client",
    "mistune", "pandocfilters", "tinycss2", "comm", "pure_eval",
    "executing", "asttokens", "decorator",

    # 科学计算 / 数据处理
    "numpy", "scipy", "scikit_learn", "pandas", "pillow",
    "joblib", "threadpoolctl", "openpyxl", "et_xmlfile",
    "sensor_msgs",

    # 其他 Web 框架/服务
    "aiohttp", "aiofiles", "aiohappyeyeballs", "aiosignal",
    "frozenlist", "multidict", "yarl", "async_timeout", "propcache",
    "uvicorn", "uvloop", "starlette", "fastapi", "pydantic",
    "pydantic_core", "httpx", "httpcore", "httptools", "anyio",
    "sniffio", "h11", "tornado", "Twisted", "txaio", "autobahn",
    "hyperlink", "constantly", "zope_interface", "websockets",
    "websocket_client", "simple_websocket", "wsproto", "wsaccel",
    "simplejson",

    # ORM / DB / 网络
    "sqlalchemy", "psycopg2", "pymysql", "redis", "hiredis",
    "paramiko", "pycrypto", "pycryptodomex", "PyNaCl", "bcrypt",
    "cryptography", "cffi", "pycparser", "SecretStorage", "keyring",
    "jeepney", "openai", "orjson", "diskcache",

    # 测试
    "pytest", "pytest_cov", "coverage", "cov_core", "nose", "nose2",
    "mock", "pluggy", "iniconfig", "tomli", "py",

    # 构建 / 打包
    "pip", "setuptools", "wheel", "distlib", "pyinstaller",
    "pyinstaller_hooks_contrib", "altgraph", "pyelftools", "Nuitka",
    "meson",

    # 杂项大库
    "grpcio", "protobuf", "lxml", "beautifulsoup4", "soupsieve",
    "pydot", "markdown_it_py", "markdown2", "mdit_py_plugins", "mdurl",
    "rich", "mpi4py", "pydocstyle", "pycodestyle", "pyflakes",
    "flake8", "mccabe", "snowballstemmer", "bandit", "pylint",
    "astroid", "scp", "Cython", "line_profiler",
    "line_profiler_pycharm",

    # setuptools 的运行时依赖
    "pkg_resources", "jaraco", "jaraco.text", "jaraco.functools",
    "jaraco.context",
]

a = Analysis(
    [os.path.join(SRC_DIR, "bag_gui.py")],
    pathex=[SRC_DIR],
    binaries=[],
    datas=[],
    hiddenimports=[],
    hookspath=[],
    hooksconfig={},
    runtime_hooks=[],
    excludes=EXCLUDES,
    noarchive=False,
    optimize=0,
)


def _dest(entry):
    return entry[0].replace("\\", "/")


# 只保留桌面 X11 运行所需的 Qt 插件；去掉 Wayland/EGLFS/linuxfb/VNC、
# 输入设备插件、GTK 主题/样式插件，以及未使用的翻译文件。
KEEP_PLUGINS = (
    "PyQt5/Qt/plugins/accessiblebridge/",
    "PyQt5/Qt/plugins/iconengines/",
    "PyQt5/Qt/plugins/imageformats/",
    "PyQt5/Qt/plugins/platforminputcontexts/",
    "PyQt5/Qt/plugins/platforms/libqxcb.so",
    "PyQt5/Qt/plugins/xcbglintegrations/",
)

a.binaries = [
    entry for entry in a.binaries
    if not _dest(entry).startswith("PyQt5/Qt/plugins/")
    or _dest(entry).startswith(KEEP_PLUGINS)
]
a.datas = [
    entry for entry in a.datas
    if not _dest(entry).startswith("PyQt5/Qt/translations/")
]

# Analysis 已把被裁掉插件的依赖（例如 GTK 库）加入 binaries，
# 这里从保留的二进制出发重新计算依赖闭包，删除不再被引用的库。
by_name = {}
for entry in a.binaries:
    by_name.setdefault(os.path.basename(_dest(entry)), entry)

reachable = set()


def _visit(entry):
    name = os.path.basename(_dest(entry))
    if name in reachable:
        return
    reachable.add(name)
    try:
        imports = bindepend.get_imports(entry[1])
    except Exception:
        return
    for imported_name, _ in imports:
        dep = by_name.get(os.path.basename(imported_name))
        if dep is not None:
            _visit(dep)


for entry in a.binaries:
    dest = _dest(entry)
    if "/" in dest or "cpython" in dest or dest.startswith("libpython"):
        _visit(entry)

a.binaries = [
    entry for entry in a.binaries
    if os.path.basename(_dest(entry)) in reachable
]

pyz = PYZ(a.pure)

exe = EXE(
    pyz,
    a.scripts,
    a.binaries,
    a.datas,
    [],
    name="bag_parser",
    debug=False,
    bootloader_ignore_signals=False,
    strip=False,
    upx=True,
    upx_exclude=[],
    runtime_tmpdir=None,
    console=True,
    disable_windowed_traceback=False,
    argv_emulation=False,
    target_arch=None,
    codesign_identity=None,
    entitlements_file=None,
)
