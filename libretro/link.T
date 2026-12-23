{
   /* The libretro API and nothing else: a libretro-common function
    * named retro_* is not an entry point, and not a root for the
    * linker to keep. */
   global:
      retro_api_version;
      retro_init;
      retro_deinit;
      retro_set_environment;
      retro_set_video_refresh;
      retro_set_audio_sample;
      retro_set_audio_sample_batch;
      retro_set_input_poll;
      retro_set_input_state;
      retro_set_controller_port_device;
      retro_get_system_info;
      retro_get_system_av_info;
      retro_get_region;
      retro_reset;
      retro_run;
      retro_serialize_size;
      retro_serialize;
      retro_unserialize;
      retro_cheat_reset;
      retro_cheat_set;
      retro_load_game;
      retro_load_game_special;
      retro_unload_game;
      retro_get_memory_data;
      retro_get_memory_size;
   local: *;
};
