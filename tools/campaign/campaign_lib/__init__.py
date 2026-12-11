"""Measurement campaign (docs/PHASE1_DESIGN.md "campaign", wave 5): stdlib-only helpers for run_campaign.py.

Modules: stats (paired statistics and frame-time metrics, ported from the C++ definitions they cite), winapi (read-only
ctypes queries), quiet (preflight classification), records (measurement records and summary rendering), runner (child
processes), measure (M1-M10), publish (the --publish gate).
"""
