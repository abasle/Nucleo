# App tables test (tst_tables): a tools program and its registration, in their own apps folder.
add_executable(tables-tools tables-tools.cpp)
target_link_libraries(tables-tools PRIVATE nucleo-tools)
file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/apps-tables/tabletest.json CONTENT "{
  \"schema\": 1,
  \"app\": \"tabletest\",
  \"name\": \"App tables test\",
  \"version\": \"${PROJECT_VERSION}\",
  \"nucleo_min_version\": \"${PROJECT_VERSION}\",
  \"tools_program\": \"$<TARGET_FILE:tables-tools>\",
  \"tasks_dir\": \"${CMAKE_CURRENT_SOURCE_DIR}/tasks\",
  \"project_model\": \"many_jobs\",
  \"folder_watch\": {\"table\": \"folders\", \"task\": \"scan_one\", \"param\": \"folder_id\", \"path_column\": \"path\",
    \"where\": {\"enabled\": 1, \"watch\": 1},
    \"due\": [{\"scan_state\": null}, {\"rescan_requested_at\": {\"after\": \"scan_started_at\"}}]},
  \"app_tables\": [
    {\"name\": \"folders\", \"target\": \"scratch\", \"table\": \"t_folders\", \"read\": true, \"write\": \"update\",
     \"columns\": {\"id\": \"integer\", \"path\": \"text\", \"owner\": \"text\", \"enabled\": \"integer\", \"scan_state\": \"text\",
                 \"scan_started_at\": \"datetime\", \"scan_finished_at\": \"datetime\", \"watch\": \"integer\",
                 \"rescan_requested_at\": \"datetime\"},
     \"key\": [\"id\"], \"id\": \"id\", \"update_columns\": [\"scan_state\", \"scan_started_at\", \"scan_finished_at\"]},
    {\"name\": \"dirs\", \"target\": \"scratch\", \"table\": \"t_dirs\", \"read\": true, \"write\": \"upsert\",
     \"columns\": {\"folder_id\": \"integer\", \"parent_id\": \"integer\", \"path\": \"text\", \"member_path\": \"text\", \"n_files\": \"integer\",
                 \"first_seen_at\": \"datetime\", \"last_seen_at\": \"datetime\"},
     \"key\": [\"path\", \"member_path\"], \"id\": \"id\", \"insert_only\": [\"first_seen_at\"],
     \"hashed_keys\": {\"path_key\": {\"of\": [\"path\", \"member_path\"]}}},
    {\"name\": \"series\", \"target\": \"scratch\", \"table\": \"t_series\", \"write\": \"upsert\",
     \"columns\": {\"dir_id\": \"integer\", \"prefix\": \"text\", \"run\": \"integer\", \"format\": \"text\", \"image_count\": \"integer\"},
     \"key\": [\"dir_id\", \"prefix\", \"run\", \"format\"], \"id\": \"id\",
     \"hashed_keys\": {\"series_key\": {\"of\": [\"prefix\", {\"column\": \"run\", \"null_as\": \"\"}, \"format\"]}}},
    {\"name\": \"files\", \"target\": \"scratch\", \"table\": \"t_files\", \"read\": true, \"write\": \"upsert\",
     \"columns\": {\"dir_id\": \"integer\", \"name\": \"text\", \"size\": \"integer\", \"mtime\": \"datetime\", \"series_id\": \"integer\",
                 \"meta\": \"json\", \"first_seen_at\": \"datetime\", \"last_seen_at\": \"datetime\", \"gone_at\": \"datetime\"},
     \"key\": [\"dir_id\", \"name\"], \"id\": \"id\", \"insert_only\": [\"first_seen_at\"],
     \"hashed_keys\": {\"name_key\": {\"of\": [\"name\"]}}},
    {\"name\": \"nowhere\", \"target\": \"absent\", \"table\": \"t_nowhere\", \"read\": true, \"columns\": {\"x\": \"text\"}}
  ]
}
")
